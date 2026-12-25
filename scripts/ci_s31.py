"""ESP32-S31 build and packaging. Entry point: scripts/ci.ps1."""
from contextlib import contextmanager, ExitStack
from datetime import datetime
from pathlib import Path
import gzip
import hashlib
import json
import os
import re
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
CI = ROOT / ".ci"
LOGS = CI / "logs"
HOST = CI / "host"
APP = ROOT / "application/edge_agent"
MODE = sys.argv[1]
COMPAT = MODE == "compat"
PROFILE = "full" if COMPAT else "realtime"
BUILD = CI / ("build-compat" if COMPAT else "build-rt")
SDKCONFIG = BUILD / "sdkconfig"
COMPONENTS = APP / "components"
FRONTEND = COMPONENTS / "http_server/frontend_source"
RT_UI = FRONTEND / "dist-realtime/index.html.gz"
FULL_UI = FRONTEND / "dist/index.html.gz"
QR = COMPONENTS / "qwen_realtime"
ENGINE = COMPONENTS / "engine"
STORE = COMPONENTS / "data_store"
S31_JSON = COMPONENTS / "s31_json"
WAVE2 = ROOT / "tests/s31_wave2"
WAVE3 = ROOT / "tests/s31_wave3"
WAVE4 = ROOT / "tests/s31_wave4"
WAVE4_SUITES = ("memory", "voice", "volume", "audio", "light", "fir", "http", "persona", "time", "weather", "wifi", "integration")
# Directory -> exact tally label. Keep Wave 2 store coverage alongside Wave 3 recovery.
WAVE3_SUITES = {
    "manifest": "manifest", "commands": "commands", "usb": "usb", "runtime": "wave3_runtime",
    "registry": "registry", "voice": "voice3", "seed": "seed3", "lua": "lua3", "cli": "cli3",
    "store": "store3", "e2e": "e2e",
}
CONTROL = COMPONENTS / "control_plane"
REGISTRY = COMPONENTS / "skill_registry"
ENGINE_DIRS = ("vm", "fleet", "oneshot", "caps", "safety")
TEST = ROOT / "tests/qwen_realtime"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
LUA = APP / "managed_components/espressif__lua/lua"
# VM and auxiliary API only. ldebug implements VM hooks, not the debug library.
LUA_UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
             "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()
ESP_SR = APP / "managed_components/espressif__esp-sr"
BOARD = "esp32_s31_coreboard1"
TARGET = "esp32s31"
IDF = Path(os.getenv("IDF_PATH") or Path(os.getenv("LOCALAPPDATA", "")) / "EdgeCraft/idf611")
TOOLS = Path(os.getenv("IDF_TOOLS_PATH") or "C:/Espressif/tools")
PY = Path(sys.executable)
IDF_CMD = [PY, IDF / "tools/idf.py"]
IDF_BUILD = [*IDF_CMD, "-B", BUILD, "-D", "CCACHE_ENABLE=OFF", "-D", f"SDKCONFIG={SDKCONFIG.as_posix()}"]
# 9a4a5151, 16 MiB S31, ESP-IDF v6.1.1. Preserve all partition entries and flags.
TABLE_SHA256 = "46a6c00b7e1e00a9880e2c0dc458da5f1c33fe62d13ae838dfb8f944fa431024"
BASELINE = dict(commit="9a4a5151", app_bytes=5133984, diram_bytes=182760, flash_images_bytes=10974304)
WAVE1_BASE = dict(commit="a28d53ab", app_bytes=3927952, diram_bytes=111760)
WAVE2_BASE = dict(commit="7ef381a3", app_bytes=3955104, diram_bytes=117978)
WAVE3_BASE = dict(commit="d23dd70f", app_bytes=3983248, diram_bytes=120932)
COMPAT_FREE = 4352
INSTALL_IMAGES = {"0x2000": "bootloader/bootloader.bin", "0x9000": "partition_table/partition-table.bin",
                  "0x10000": "ota_data_initial.bin", "0x20000": "edge_agent.bin"}
VERSION = sys.argv[2] if len(sys.argv) > 2 else ""
REPORT = dict(schema="local-ci-report/v1", project="esp-claw", mode=MODE,
              timestamp=datetime.now().astimezone().isoformat(timespec="seconds"),
              git_head=None, git_branch=None, git_dirty=None, steps=[], artifacts=[], status="FAIL")


def require(ok, msg):
    if not ok:
        raise RuntimeError(msg)


def prepare_output_dir(path):
    require(path.resolve() == path, f"CI output directory must not be redirected: {path}")
    path.mkdir(exist_ok=True)


def rel(path):
    return path.relative_to(ROOT).as_posix()


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def artifact(path):
    data = path.read_bytes()
    require(data, f"Empty artifact: {path}")
    return dict(path=rel(path), size_bytes=len(data), sha256=hashlib.sha256(data).hexdigest())


@contextmanager
def step(name, command=None):
    start = time.monotonic()
    entry = dict(name=name, command=command or name, status="FAIL", exit_code=1)
    REPORT["steps"].append(entry)
    print(f"\n--- {name} ---", flush=True)
    try:
        yield entry
        entry.update(status="PASS", exit_code=0)
    except Exception as exc:
        entry["summary"] = str(exc)
        raise
    finally:
        entry["duration_sec"] = round(time.monotonic() - start, 3)


def run(name, cmd, cwd=ROOT, env=None, redact_path=None):
    cmd = list(map(str, cmd))
    if redact_path:
        path = Path(redact_path).resolve()
        hidden = re.compile(re.escape(str(path)) + "|" + re.escape(path.as_posix()), re.I)
    with step(name, subprocess.list2cmdline(cmd)) as entry:
        log = LOGS / (name + ".log")
        entry.update(log=rel(log), cwd=rel(cwd))
        with log.open("w", encoding="utf-8") as stream, subprocess.Popen(
                cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace") as process:
            for line in process.stdout:
                if redact_path:
                    line = hidden.sub("<external-cli>", line)
                stream.write(line)
                print(line, end="", flush=True)
            code = process.wait()
        if code:
            entry["exit_code"] = code
            raise RuntimeError(f"{name} exited {code}, see {rel(log)}")
        output = log.read_text(encoding="utf-8").strip()
        entry["warnings"] = len(re.findall(r"(?im)\bwarning\b", output))
        entry["summary"] = output.splitlines()[-1][:200] if output else "OK"
        return output


def git_state(suffix=""):
    head = run("git_head" + suffix, ["git", "rev-parse", "HEAD"])
    dirty = bool(run("git_status" + suffix, ["git", "status", "--porcelain"]))
    if suffix:
        require(head == REPORT["git_head"], "HEAD changed during CI")
        REPORT["git_dirty"] |= dirty
    else:
        branch = run("git_branch", ["git", "branch", "--show-current"])
        REPORT.update(git_head=head, git_branch=branch, git_dirty=dirty)
    if MODE == "release":
        require(not dirty, "Release requires a clean working tree")
        require(re.fullmatch(r"v\d+\.\d+\.\d+", VERSION), "Use -Version vX.Y.Z")


def board_cache_stale(source, generated):
    if not generated.is_file() or generated.stat().st_mtime_ns < source.stat().st_mtime_ns:
        return True
    # A checkout or cache restore can preserve timestamps across revisions.
    lines = set(generated.read_text(encoding="utf-8").splitlines())
    return f'CONFIG_ESP_BOARD_NAME="{BOARD}"' not in lines or any(
        line not in lines for line in source.read_text(encoding="utf-8").splitlines()
        if line.startswith("CONFIG_"))


@contextmanager
def protect_local_file(path):
    # bmgr always deletes build/CMakeCache.txt and can remove sdkconfig on a
    # board switch, even with -B and a separate SDKCONFIG. Keep the original
    # next to the file until the subprocess has exited, including on failure.
    saved = path.with_name(path.name + ".ci-preserved")
    require(not os.path.lexists(saved), f"Interrupted board setup. Recover {saved} before proceeding")
    require(not path.is_symlink(), f"Unexpected local configuration link: {path}")
    if not path.exists():
        yield
        return
    require(path.is_file(), f"Unexpected local configuration: {path}")
    path.rename(saved)
    try:
        yield
    finally:
        generated = None
        if os.path.lexists(path):
            generated = path.with_name(f"{path.name}.ci-unexpected-{time.time_ns()}")
            path.rename(generated)
        saved.rename(path)
        require(generated is None, f"Unexpected board setup output preserved at {generated}")


def idf_environment():
    require(BUILD.resolve() == BUILD, "CI build directory must not be redirected")
    paths = [PY.parent, IDF / "tools", TOOLS / "riscv32-esp-elf/esp-15.2.0_20251204/riscv32-esp-elf/bin",
             TOOLS / "cmake/4.0.3/bin", TOOLS / "ninja/1.12.1", TOOLS / "esp32ulp-elf/2.38_20240113/esp32ulp-elf/bin"]
    os.environ.update(IDF_PATH=IDF.as_posix(), IDF_TARGET=TARGET, IDF_TOOLS_PATH=TOOLS.as_posix(),
                      IDF_PYTHON_ENV_PATH=str(PY.parent.parent), IDF_VERSION="6.1.1", ESP_IDF_VERSION="6.1.1",
                      IDF_CCACHE_ENABLE="0", ESP_ROM_ELF_DIR=(TOOLS / "esp-rom-elfs/20241011").as_posix(),
                      PYTHONUTF8="1", PYTHONDONTWRITEBYTECODE="1", CI="true", COREPACK_ENABLE_DOWNLOAD_PROMPT="0",
                      PATH=os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"])


def toolchain():
    idf_environment()
    local = CI / "bmgr"
    if not all((local / folder).exists() for folder in ("esp_bmgr_assist-0.8.4.dist-info",
                                                         "filelock-4.6.1.dist-info", "esp_bmgr_py/idf_injector.py")):
        run("bmgr_install", [PY, "-m", "pip", "install", "--disable-pip-version-check", "--target", local,
                             "--no-deps", "--upgrade", "esp-bmgr-assist==0.8.4", "filelock==4.6.1"])
    (local / "sitecustomize.py").write_text("import esp_bmgr_py.idf_injector\n", encoding="ascii")
    os.environ["PYTHONPATH"] = str(local)
    require("v6.1.1" in run("idf_version", [*IDF_CMD, "--version"], APP), "Expected ESP-IDF v6.1.1")
    defaults = COMPONENTS / "gen_bmgr_codes/board_manager.defaults"
    board_source = APP / "boards/espressif" / BOARD / "sdkconfig.defaults.board"
    refresh = MODE != "fast" or board_cache_stale(board_source, defaults)
    if refresh:
        with ExitStack() as stack:
            for path in (APP / "sdkconfig", APP / "build/CMakeCache.txt", APP / "build/config/sdkconfig.json"):
                stack.enter_context(protect_local_file(path))
            run("board", [*IDF_CMD, "bmgr", "-c", "./boards", "-b", BOARD], APP)
        require(not board_cache_stale(board_source, defaults), "Board generation did not apply S31 defaults")
    # When the developer has a local sdkconfig, bmgr skips defaults injection.
    # Explicitly layer board defaults last and regenerate only our own config.
    common = APP / "sdkconfig.defaults"
    os.environ["SDKCONFIG_DEFAULTS"] = f"{common.as_posix()};{defaults.as_posix()}"
    if COMPAT:
        compat = CI / "compat.defaults"
        compat.write_text("CONFIG_QWEN_REALTIME_ONLY=n\nCONFIG_BT_ENABLED=y\nCONFIG_ESP_WIFI_NVS_ENABLED=y\n"
                          "CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=n\n"
                          "CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG=y\n",
                          encoding="ascii")
        os.environ["SDKCONFIG_DEFAULTS"] += ";" + compat.as_posix()
    # Managed dependencies are shared by both build trees. Retry configuration
    # after a failed profile switch, but not just because build outputs are absent.
    active = CI / "configured-profile"
    # IDF expands SRC_DIRS only when configuring. A fast build must also pick
    # up new and removed components, source directories and translation units.
    roots = (APP / "main", QR, ENGINE, COMPONENTS / "board_profile", STORE, S31_JSON, CONTROL, REGISTRY)
    sources = sorted(rel(path) for root in roots for path in (root, *root.rglob("*"))
                     if "__pycache__" not in path.parts
                     and (path.is_dir() or path.suffix == ".c" or path.name == "CMakeLists.txt"))
    signature = json.dumps([PROFILE, sources])
    if (refresh or not SDKCONFIG.exists() or common.stat().st_mtime_ns > SDKCONFIG.stat().st_mtime_ns
            or defaults.stat().st_mtime_ns > SDKCONFIG.stat().st_mtime_ns
            or not (BUILD / "config/sdkconfig.json").exists()
            or not (CJSON / "cJSON.c").exists() or not (BUILD / "CMakeCache.txt").exists()
            or not (LUA / "lua.h").is_file()
            or not (BUILD / "build.ninja").exists()
            or not active.is_file() or active.read_text(encoding="ascii") != signature):
        active.unlink(missing_ok=True)
        SDKCONFIG.unlink(missing_ok=True)
        run("reconfigure", [*IDF_BUILD, "reconfigure"], APP)
        active.write_text(signature, encoding="ascii")


def host_tally(name, result):
    # A soak line reports balanced cJSON allocations, not test assertions.
    formats = {
        "audio": r"audio: {} PASS",
        "cache": r"cache: {} checks PASS",
        "ack": r"ack: {} checks PASS",
        "render_ack": r"render_ack: {} checks PASS",
        "config": r"Qwen config: {} checks PASS",
        "profile": r"profile: {} checks PASS",
        "app_config": r"app_config: {} checks PASS",
        "config_api": r"Qwen HTTP/NVS: {} checks PASS, [0-9]+ commits",
        "service": r"service: {} checks PASS",
        "net": r"net: {} checks PASS",
        "greeting": r"greeting: {} checks PASS",
        "light": r"light: {} checks PASS",
        "lua": r"lua: {} checks PASS",
        "skills": r"skills: {} checks PASS",
        "script_store": r"script_store: {} checks PASS",
        "lua_cli": r"lua_cli: {} checks PASS",
        "engine_no_twdt": r"engine startup fault: {} checks PASS",
    }
    fmt = formats.get(name, re.escape(name) + ": {} checks PASS")
    pattern = re.compile(fmt.format(r"([1-9][0-9]*)/([1-9][0-9]*)"))
    require(not re.search(r"\bFAIL(?:ED|URE)?\b", result, re.I), f"Failure in {name} log")
    prefix = fmt.split(":", 1)[0] + ":"
    lines = [line for line in result.splitlines() if line.startswith(prefix)]
    match = pattern.fullmatch(lines[0]) if len(lines) == 1 else None
    require(match and match[1] == match[2],
            f"Missing, ambiguous or incomplete PASS tally: {name}")
    return int(match[1])


def host_lua(cc, env):
    # Keep upstream warning policy local to Lua, and mirror the device ABI.
    output = HOST / "lua-objects"
    prepare_output_dir(output)
    stack = read(BUILD / "config/sdkconfig.json")["LUA_MAXSTACK"]
    flags = ["-DLUA_32BITS=1", "-I", LUA]
    run("compile_lua_core", [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Wno-unused-function",
                             *flags, f"-DLUAI_MAXSTACK={stack}", "-DLUAI_MAXCCALLS=32", "-c",
                             *(LUA / f"{unit}.c" for unit in LUA_UNITS)], cwd=output, env=env)
    return ["-pedantic", *flags, "-I", ENGINE / "include", "-I", QR / "lua", QR / "lua/qr_lua.c",
            *(output / f"{unit}.o" for unit in LUA_UNITS), "-lm"]


def host():
    prepare_output_dir(HOST)
    compiler = os.getenv("HOST_CC") or "D:/msys64/ucrt64/bin/gcc.exe"
    cc = Path(shutil.which(compiler) or compiler).resolve(strict=True)
    env = dict(os.environ, HOST_CC=str(cc.resolve()), IDF_PATH=str(IDF.resolve()),
               PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    common = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
    run("pack_skills", [PY, "-B", QR / "lua/pack_skills.py", QR / "lua/skills", HOST / "qr_skill_bundle.h"])
    lua = host_lua(cc, env)
    config = QR / "config"
    # Keep the packet parser and outbound encoder independent of persona storage.
    json_args = ["-pthread", "-I", CJSON, "-I", S31_JSON / "include",
                 S31_JSON / "s31_json.c", CJSON / "cJSON.c"]
    protocol = ["-pedantic", "-I", QR / "net", "-I", config, "-I", ENGINE / "include",
                QR / "net/qr_protocol.c", *json_args]
    updates = [*protocol, QR / "net/qr_update.c", config / "qr_profile.c"]
    dialogue = [*updates, QR / "net/qr_persona.c", config / "qr_config.c"]
    suites = {
        "audio": ["-pedantic", "-I", QR / "audio", QR / "audio/qr_audio_dsp.c"],
        "cache": ["-pedantic", "-I", QR / "audio", "-I", config,
                  QR / "audio/qr_cache.c", QR / "audio/qr_adpcm.c", config / "qr_profile.c", *json_args],
        "light": ["-pedantic", "-I", QR, "-I", COMPONENTS / "board_profile/include"],
        "lua": lua,
        "skills": ["-DQR_SCRIPT_SKILLS=1", "-I", HOST, *updates, QR / "lua/qr_skills.c", *lua],
        "script_store": ["-pedantic", "-I", HOST, "-I", QR / "lua", "-I", STORE / "include",
                         QR / "lua/qr_script_store.c"],
        "config": ["-pedantic", "-I", config, config / "qr_config.c"],
        "profile": ["-I", TEST / "profile_mocks", "-I", STORE / "include",
                    *dialogue, config / "qr_profile_nvs.c"],
        "app_config": ["-DESP_PLATFORM", "-DCONFIG_QWEN_REALTIME_ONLY=1", "-I", TEST / "app_config_mocks",
                       "-I", COMPONENTS / "app_config/include", COMPONENTS / "app_config/app_config.c"],
        "service": ["-pedantic", "-DESP_PLATFORM",
                    "-I", TEST / "service_mocks", "-I", QR / "include",
                    "-I", QR / "audio", "-I", QR / "net", "-I", config,
                    QR / "qwen_realtime.c", config / "qr_config.c"],
        # test_net includes qr_transport.c with socket mocks in its own translation unit.
        "net": ["-I", QR, *dialogue],
        "greeting": ["-I", QR / "audio", *protocol, QR / "net/qr_greeting.c",
                     QR / "audio/qr_cache.c", QR / "audio/qr_adpcm.c", config / "qr_profile.c"],
        "config_api": ["-DESP_PLATFORM", "-DCONFIG_QWEN_REALTIME=1", "-DCONFIG_QWEN_REALTIME_ONLY=1",
                       "-I", TEST / "config_mocks", "-I", COMPONENTS / "app_config/include",
                       "-I", QR / "include", "-I", config, "-I", STORE / "include",
                       config / "qr_config.c", config / "qr_config_nvs.c", config / "qr_profile.c",
                       *json_args,
                       COMPONENTS / "http_server/http_server_qwen_api.c",
                       COMPONENTS / "http_server/http_server_core.c",
                       COMPONENTS / "http_server/http_server_status_api.c"],
    }
    counts = REPORT["host_tests"] = {}
    for name, args in suites.items():
        exe = HOST / f"test_{name}.exe"
        run(f"compile_{name}", [*common, TEST / f"test_{name}.c", *args, "-o", exe], env=env)
        if name == "script_store":
            with tempfile.TemporaryDirectory(prefix="script-store-", dir=HOST) as path:
                result = run(f"test_{name}", [exe], cwd=Path(path), env=env)
        else:
            result = run(f"test_{name}", [exe], env=env)
        counts[name] = host_tally(name, result)
    ack = run("test_ack", [PY, "-B", TEST / "test_ack.py", cc.resolve()], env=env)
    counts["ack"] = host_tally("ack", ack)
    rendered = run("test_render_ack", [PY, "-B", TEST / "test_render_ack.py"], env=env)
    counts["render_ack"] = host_tally("render_ack", rendered)
    external_cli = env.get("ESPCLAW_EDGECRAFT_CLI")
    cli = run("test_lua_cli", [PY, "-B", TEST / "test_lua_cli.py", cc.resolve()],
              env=env, redact_path=external_cli)
    counts["lua_cli"] = host_tally("lua_cli", cli)
    if external_cli:
        require(cli.splitlines().count("EdgeCraft CLI interoperability 1025B PASS") == 1,
                "Missing or ambiguous EdgeCraft CLI interoperability result")
        REPORT["edgecraft_cli_interop"] = dict(status="PASS", source_bytes=1025, transport="host_bridge")
    engine_sources = [src for directory in ENGINE_DIRS for src in sorted((ENGINE / directory).glob("*.c"))]
    heap = IDF / "components/heap"
    run("compile_engine_heap", [cc, "-std=gnu11", "-O2", "-DMIN(a,b)=((a)<(b)?(a):(b))",
                                "-I", heap / "include", "-I", heap / "tlsf/include", "-I", heap / "tlsf",
                                "-c", heap / "multi_heap.c", heap / "tlsf/tlsf.c"], cwd=HOST, env=env)
    exe = HOST / "test_engine.exe"
    run("compile_engine", [*common, "-DENGINE_HOST_TEST=1", "-DENGINE_HOST_MULTI_HEAP=1", "-pthread",
                           "-I", heap / "include", "-I", ENGINE / "include", "-I", ENGINE,
                           WAVE2 / "engine/test_engine.c", *engine_sources, HOST / "multi_heap.o",
                           HOST / "tlsf.o", *lua, "-o", exe], env=env)
    counts["engine"] = host_tally("engine", run("test_engine", [exe], env=env))
    startup = run("test_engine_no_twdt", [exe, "--no-twdt"], env=env)
    counts["engine_no_twdt"] = host_tally("engine_no_twdt", startup)
    require(counts["engine_no_twdt"] >= 5, "Incomplete engine TWDT startup fault coverage")
    wave2_host(cc, env, counts)
    wave3_host(env, counts)
    wave4_host(env, counts)
    REPORT["host_checks_passed"] = sum(counts.values())


def wave2_host(cc, env, counts):
    board = WAVE2 / "board"
    exe = HOST / "test_board.exe"
    run("compile_board", [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                          "-I", board, "-I", QR / "audio", "-I", APP / "boards/espressif" / BOARD,
                          board / "test_board.c", "-o", exe], env=env)
    counts["board"] = host_tally("board", run("test_board", [exe], env=env))
    profile = WAVE2 / "profile"
    config = QR / "config"
    exe = HOST / "test_profile_compat.exe"
    run("compile_profile_compat", [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                                   "-DCONFIG_QWEN_REALTIME_ONLY=0", "-I", profile, "-I", config,
                                   profile / "test_compat.c", config / "qr_profile.c",
                                   config / "qr_profile_nvs.c", "-o", exe], env=env)
    counts["profile_compat"] = host_tally("profile_compat", run("test_profile_compat", [exe], env=env))
    runners = {name: WAVE2 / name / "run.py" for name in ("store", "mount", "json", "runtime", "voice")}
    runners["seed"] = WAVE2 / "seed/test_seed.py"
    if (WAVE2 / "profile/run.py").is_file():
        runners["profile"] = WAVE2 / "profile/run.py"
    output = CI / "wave2-mount"
    for name, runner in runners.items():
        key = "wave2_" + name
        args = [cc.resolve()] if name == "store" else []
        if name == "mount":
            prepare_output_dir(output)
            for filename in ("report.json", "storage_factory.bin", "after.bin", "people.json",
                             "profile_after.bin", "recreated.json"):
                (output / filename).unlink(missing_ok=True)
        result = run("test_" + key, [PY, "-B", runner, *args], env=env)
        with step("verify_" + key) as entry:
            counts[key] = verify_mount(result, output) if name == "mount" else host_tally(name, result)
            entry["checks_passed"] = counts[key]


def wave3_host(env, counts):
    with step("verify_wave3_suites") as entry:
        found = {p.parent.name for p in WAVE3.glob("*/run.py") if p.is_file()}
        require(found == WAVE3_SUITES.keys(),
                f"Wave 3 runners missing={sorted(WAVE3_SUITES.keys() - found)}, "
                f"unregistered={sorted(found - WAVE3_SUITES.keys())}")
        entry.update(suites=list(WAVE3_SUITES), suite_count=len(found))
    for name, label in WAVE3_SUITES.items():
        key = "wave3_" + name
        cmd = [PY, "-B", WAVE3 / name / "run.py"]
        if name == "e2e":
            output = CI / "wave3-e2e"
            prepare_output_dir(output)
            for filename in ("report.json", "factory.bin", "after.bin"):
                (output / filename).unlink(missing_ok=True)
            cmd.extend(["--out", output])
        result = run("test_" + key, cmd, env=env)
        with step("verify_" + key) as entry:
            require(not re.search(r"\bSKIP(?:PED)?\b", result, re.I), f"Skipped check in {key}")
            count = host_tally(label, result)
            if name == "e2e":
                verify_wave3_e2e(output, count)
            counts[key] = entry["checks_passed"] = count
    with step("wave3_summary") as entry:
        passed = {key: value for key, value in counts.items() if key.startswith("wave3_")}
        require(passed.keys() == {"wave3_" + name for name in WAVE3_SUITES}, "Incomplete Wave 3 results")
        entry.update(summary=f"{len(passed)}/{len(WAVE3_SUITES)} suites PASS", checks_passed=sum(passed.values()))


def wave4_host(env, counts):
    with step("verify_wave4_suites") as entry:
        legacy = set(("audio cache light lua skills script_store config profile app_config service net greeting "
                      "config_api ack render_ack lua_cli engine engine_no_twdt board profile_compat wave2_store "
                      "wave2_mount wave2_json wave2_runtime wave2_voice wave2_seed").split())
        legacy.update("wave3_" + name for name in WAVE3_SUITES)
        require(legacy <= counts.keys(), f"Missing earlier Host suites: {sorted(legacy - counts.keys())}")
        found = {p.parent.name for p in WAVE4.glob("*/run.py") if p.is_file()}
        expected = set(WAVE4_SUITES)
        require(found == expected, f"Wave 4 runners missing={sorted(expected - found)}, "
                f"unregistered={sorted(found - expected)}")
        entry.update(suites=list(WAVE4_SUITES), suite_count=len(found), earlier_suite_count=len(counts))
    evidence = REPORT["wave4_suites"] = {}
    for name in WAVE4_SUITES:
        key = "wave4_" + name
        runner = WAVE4 / name / "run.py"
        cmd = [PY, "-B", runner]
        if name == "integration":
            output = CI / "wave4-integration"
            prepare_output_dir(output)
            (output / "report.json").unlink(missing_ok=True)
            cmd.extend(["--out", output])
        result = run("test_" + key, cmd, env=env)
        with step("verify_" + key) as entry:
            # FIR also replays the original cache tests. Never count those lines twice.
            labels = re.findall(r"(?m)^[ \t]*([a-zA-Z_]\w*4)[ \t]*:", result)
            require(labels == [name + "4"], f"Missing or conflicting Wave 4 labels in {key}: {labels}")
            require(not re.search(r"\bSKIP(?:PED)?\b", result, re.I), f"Skipped check in {key}")
            count = host_tally(name + "4", result)
            if name == "integration":
                verify_wave4_integration(output, count)
            counts[key] = entry["checks_passed"] = count
            evidence[name] = dict(checks_passed=count, runner=artifact(runner),
                                  log=artifact(LOGS / f"test_{key}.log"))
    with step("wave4_summary") as entry:
        require(evidence.keys() == expected, "Incomplete Wave 4 results")
        entry.update(summary=f"{len(evidence)}/{len(expected)} suites PASS",
                     checks_passed=sum(item["checks_passed"] for item in evidence.values()))


def verify_wave4_integration(output, count):
    path = output / "report.json"
    report = read(path)
    checks = report["checks"]
    require(report["suite"] == "integration4" and report["ok"] is True
            and type(report["passed"]) is int and type(report["total"]) is int
            and isinstance(checks, list) and report["passed"] == report["total"] == len(checks) == count
            and all(isinstance(name, str) and name.strip() for name in checks) and len(set(checks)) == count,
            "Wave 4 integration evidence disagrees with PASS tally")
    evidence = report["evidence"]
    counters = ("erases", "writes", "programmed", "syncs")
    files = ("people_sha256", "volume_sha256")

    # The runner records cold/recovery as operations and keeps the
    # scenario-specific labels in the assertion list.
    labels = set(checks)

    def boot(row, name, previous=None, *, label=None, readonly=False, snapshot=True):
        label = label or name
        require(f"{label} full NOR input and output" in labels, f"Missing Wave 4 boot label: {label}")
        require(row["name"] == name, f"Missing Wave 4 boot: {name}")
        for field in ("before", "after", *(files if snapshot else ())):
            require(isinstance(row[field], str) and re.fullmatch("[0-9a-f]{64}", row[field]),
                    f"Invalid Wave 4 {name} {field} digest")
        require(previous is None or row["before"] == previous, f"Broken Wave 4 media chain at {name}")
        require(all(type(row[k]) is int and row[k] >= 0 for k in counters), f"Invalid media counters at {name}")
        if readonly:
            require(f"{label} zero writes and unchanged SHA256" in labels
                    and row["before"] == row["after"] and not any(row[k] for k in counters),
                    f"Unexpected Wave 4 media activity at {name}")
        return row["after"]

    boots, cuts, faults = (evidence[key] for key in ("boots", "cuts", "faults"))
    require(all(isinstance(rows, list) and rows for rows in (boots, cuts, faults)),
            "Missing Wave 4 boot, cut or fault evidence")
    sequence = ("populate", "read-1", "read-2", "read-3", "edit-tenth", "read-tenth", "stale-revision",
                "wrong-source", "activate-0", "guest", "activate-3", "reject", "cancel", "cold")
    previous = evidence["factory"]
    require(len(boots) == len(sequence) and previous and previous != evidence["final"],
            "Incomplete Wave 4 boot sequence")
    for index, (row, name) in enumerate(zip(boots, sequence)):
        readonly = name not in ("populate", "edit-tenth", "activate-0", "activate-3", "cancel")
        previous = boot(row, name, previous, readonly=readonly)
        if readonly or name == "cancel":
            require(all(row[k] == boots[index - 1][k] for k in files), f"Unexpected file mutation at {name}")
        else:
            require(row["before"] != previous and row["syncs"] > 0, f"Missing durable write at {name}")
    require(previous == evidence["final"], "Wave 4 final NOR digest mismatch")

    # Compare both files to independent successful writes from the same NOR
    # image. A consistent SHA chain alone could still accept a mixed snapshot.
    controls = evidence["controls"]
    require(controls.keys() == {"people", "volume"}, "Missing Wave 4 write controls")
    for target, (write, confirm) in controls.items():
        updated = boot(write, target, previous)
        boot(confirm, "cold", updated, label=target + "-confirmed", readonly=True)
        require(updated != previous and write["syncs"] == 3
                and all(write[k] == confirm[k] and (write[k] != boots[-1][k]) == (k == target + "_sha256")
                        for k in files), f"Invalid independent {target} write")
    old = {"before_data", "after_data", "prepare_torn"}
    new = {"prepare_sync", "after_prepare", "after_backup", "after_publish", "after_verify",
           "commit_torn", "commit_sync", "after_commit", "after_cleanup"}
    remaining = {(target, stage) for target in controls for stage in old | new}
    for case in cuts:
        target, stage = case["target"], case["stage"]
        require((target, stage) in remaining, f"Unknown or repeated Wave 4 cut: {target}/{stage}")
        remaining.remove((target, stage))
        prefix = f"{target}-{stage}"
        cut, recovery, cold = (case[key] for key in ("cut", "recovery", "cold"))
        after = boot(cut, prefix, previous, snapshot=False)
        after = boot(recovery, "recovery", after, label=prefix + "-recovery")
        boot(cold, "cold", after, label=prefix + "-cold", readonly=True)
        expected = boots[-1] if stage in old else controls[target][0]
        require((stage == "before_data" or cut["syncs"] > 0)
                and case["expected"] == ("old" if stage in old else "new")
                and all(cold[k] == recovery[k] == expected[k] for k in files),
                f"Incorrect Wave 4 recovery snapshot at {prefix}")
    require(not remaining, f"Missing Wave 4 cuts: {sorted(remaining)}")
    reasons = {"blank": "storage_invalid_or_uninitialized", "profile_missing_journal": "profile_missing_journal",
               "journal_corrupt": "journal_corrupt"}
    for row in faults:
        name = row["name"]
        require(name in reasons and row["reason"] == reasons[name], f"Incorrect Wave 4 fault: {name}")
        del reasons[name]
        boot(row, name, readonly=True, snapshot=False)
    require(not reasons, f"Missing Wave 4 faults: {sorted(reasons)}")
    REPORT["wave4_integration"] = dict(report=artifact(path), checks_passed=count, evidence=evidence)


def verify_wave3_faults(faults):
    expected = {
        "blank": (False, 6, "storage_invalid_or_uninitialized", "2小时3分钟4秒"),
        "journal_corrupt": (True, 0, "journal_corrupt", "invalid_call"),
    }
    require(isinstance(faults, list) and len(faults) == len(expected)
            and {case["name"] for case in faults} == expected.keys(), "Incomplete Wave 3 NOR fault cases")
    blank_hash = hashlib.sha256(b"\xff" * (3 * 1024 * 1024)).hexdigest()
    for case in faults:
        name = case["name"]
        volume, skills, reason, duration = expected[name]
        startup = case["startup"]
        require(case["volume_ready"] is volume and case["ready"] is False and case["reason"] == reason
                and type(case["skills"]) is int and case["skills"] == skills
                and case["duration"] == duration and case["commit_error"] == "storage_unavailable",
                f"Invalid Wave 3 fallback or write rejection: {name}")
        require(type(startup["legacy_opens"]) is int and startup["legacy_opens"] == 0 and startup["qrp1"] is None
                and all(type(row[key]) is int and row[key] == 0 for row in (startup, case)
                        for key in ("erases", "writes", "programmed", "syncs"))
                and re.fullmatch("[0-9a-f]{64}", case["before"]) and case["before"] == case["after"]
                and (case["before"] == blank_hash) == (name == "blank"),
                f"Unexpected Wave 3 NOR fault activity: {name}")


def verify_wave3_e2e(output, count):
    report_path = output / "report.json"
    evidence = read(report_path)
    checks = evidence["checks"]
    require(evidence["ok"] is True and type(evidence["passed"]) is int and type(evidence["total"]) is int
            and isinstance(checks, list) and evidence["passed"] == evidence["total"] == len(checks) == count
            and all(c["ok"] is True and isinstance(c["name"], str) and c["name"].strip() for c in checks),
            "Wave 3 E2E checks do not match the PASS tally")
    images = {}
    for key in ("factory", "after"):
        path = output / (key + ".bin")
        image = images[key] = artifact(path)
        info = evidence[key]
        require(Path(info["path"]) in (Path(path.name), path, path.relative_to(ROOT))
                and type(info["size"]) is int and image["size_bytes"] == info["size"] == 3 * 1024 * 1024
                and image["sha256"] == info["sha256"], f"Invalid Wave 3 NOR evidence: {key}")
    require(images["factory"]["sha256"] != images["after"]["sha256"], "Unchanged Wave 3 NOR image")
    boots = evidence["boots"]
    require(isinstance(boots, list) and len(boots) == 3, "Expected 3 Wave 3 NOR boots")
    previous_hash = images["factory"]["sha256"]
    for index, (boot, skills) in enumerate(zip(boots, (6, 7, 5)), 1):
        media = ("erases", "writes", "programmed", "syncs")
        activity = [boot[key] for key in media]
        startup = [boot["startup"][key] for key in media]
        require(type(boot["skills"]) is int and boot["skills"] == skills
                and boot["before"] == previous_hash and re.fullmatch("[0-9a-f]{64}", boot["after"])
                and all(type(value) is int and value >= 0 for value in activity + startup)
                and (boot["startup"]["syncs"] == 3 if index == 1 else not any(startup)),
                f"Invalid Wave 3 NOR boot evidence at boot {index}")
        if index == 3:
            require(not any(activity) and boot["after"] == previous_hash, "Wave 3 read-only boot changed NOR")
        else:
            require(all(end > start for end, start in zip(activity, startup)) and boot["after"] != previous_hash,
                    f"Missing Wave 3 NOR changes at boot {index}")
        previous_hash = boot["after"]
    require(previous_hash == images["after"]["sha256"], "Wave 3 final NOR SHA-256 mismatch")
    verify_wave3_faults(evidence["faults"])
    stops, dropped = evidence["compile_stops"], evidence["dropped"]
    require(type(stops) is int and stops >= 1 and type(dropped) is int and dropped >= 3,
            "Missing Wave 3 compile STOP or lost ACK injections")
    rounds = evidence["rounds"]
    require(isinstance(rounds, list) and len(rounds) == 20, "Expected 20 Wave 3 upload rounds")
    previous = 0
    seen = set()
    for index, item in enumerate(rounds, 1):
        crc, manifest, rev = item["script_crc32"], item["manifest_crc32"], item["script_rev"]
        require(type(item["index"]) is int and item["index"] == index and item["listed"] is True
                and type(item["script_bytes"]) is int and item["script_bytes"] == 12 * 1024 and crc not in seen
                and re.fullmatch("[0-9a-f]{8}", crc) and crc == item["read_crc32"]
                and re.fullmatch("[0-9a-f]{8}", manifest) and manifest == item["manifest_read_crc32"]
                and re.fullmatch("[1-9][0-9]*", rev) and rev == item["skill_rev"]
                and previous < int(rev) < 2**64, f"Invalid Wave 3 upload evidence at round {index}")
        seen.add(crc)
        previous = int(rev)
    REPORT["wave3_e2e"] = dict(evidence=artifact(report_path), images=images, checks_passed=count,
                                rounds=rounds, boots=boots, faults=evidence["faults"],
                                compile_stops=stops, dropped=dropped,
                                scope="Host simulation, no hardware")


def verify_mount(result, output):
    image = artifact(output / "storage_factory.bin")
    report_path = output / "report.json"
    evidence = read(report_path)
    cases = evidence["cases"]
    # Four control cases exercise the factory, normal writes, rollover and
    # migration. All fault cases must preserve every byte of the NOR image.
    controls = {"factory", "writable", "wrap", "legacy"}
    faults = set(cases) - controls
    required = {"blank", "cfg", "state_a", "state_b", "both", "version", "first_read", "fat_read",
                "unmount", "close_unmount", "mutators", "bad_fat", "bad_bpb", "geometry", "bad_record",
                "mismatched_record", "publish", "runtime_read", "logical_read"}
    require(controls <= cases.keys() and required <= faults, f"Missing NOR cases: {(controls | required) - cases.keys()}")
    chain = evidence["transactions"]
    # Expected prepare sequence, commit sequence and fsync count from txn_cases.h.
    phases = {"txn_factory": (0, 0, 0), "txn_edit": (3, 3, 9), "txn_cut": (4, 3, 2),
              "txn_recover": (4, 4, 1), "txn_delete": (5, 5, 3), "txn_final": (5, 5, 0)}
    profiles = evidence["profile_lifecycle"]
    profile_phases = {"profile_delete": (6, 6, 3), "profile_recreate": (7, 7, 3), "profile_final": (7, 7, 0)}
    logged = [line.split()[0] for line in result.splitlines() if line.startswith(("txn_", "profile_"))]
    require(list(chain) == list(phases) and list(profiles) == list(profile_phases)
            and logged == [*phases, *profile_phases] and cases.keys().isdisjoint(logged),
            f"Invalid boot order: store={list(chain)}, profile={list(profiles)}, log={logged}")
    phases.update(profile_phases)
    summaries = [line for line in result.splitlines() if line.startswith("PASS ")]
    require(summaries == [f"PASS {len(faults)} fault cases, 3 MiB NOR simulation, IDF WL + FatFs + BDL",
                          f"PASS {len(chain)} store boots including after_backup error recovery",
                          "PASS 3 profile boots including explicit recreation after deletion"]
            and not re.search(r"\bFAIL(?:ED|URE)?\b", result, re.I), "Invalid NOR simulation tally")
    require(evidence["sector_bytes"] == 4096 and evidence["samples"] == 32, "Unexpected NOR measurement geometry")
    require(image["size_bytes"] == 3 * 1024 * 1024
            and image["sha256"] == evidence["factory"] == cases["factory"]["before"],
            "Factory image size or SHA-256 mismatch")
    logical = cases["logical_read"]
    require(logical["reason"] == "storage_io_failed" and logical["injected"] == 1
            and logical["before"] == logical["after"] == image["sha256"],
            "Expected injected WL read failure on an unchanged factory image")
    require(cases["bad_bpb"]["reason"] == "storage_mount_failed",
            "Invalid BPB must report a mount failure")
    previous = image["sha256"]
    clusters = (chain["txn_factory"]["j0_cluster"], chain["txn_factory"]["j1_cluster"])
    require(min(clusters) >= 2 and clusters[0] != clusters[1], f"Invalid journal clusters: {clusters}")
    for name, item in (cases | chain | profiles).items():
        unchanged = name in faults or name in ("factory", "txn_factory", "txn_final", "profile_final")
        lines = [line for line in result.splitlines() if line.startswith(name + " ")]
        metrics = {k: str(v) for k, v in item.items() if k not in ("before", "after")}
        require(len(lines) == 1 and lines[0].endswith(f" unchanged={unchanged}")
                and len(lines[0].split()) == len(metrics) + 2
                and dict(pair.split("=", 1) for pair in lines[0].split()[1:-1]) == metrics
                and all(re.fullmatch("[0-9a-f]{64}", item[key]) for key in ("before", "after"))
                and (item["before"] == item["after"]) == unchanged, f"Invalid NOR evidence: {name}")
        if unchanged:
            require(item["erases"] == item["writes"] == 0, f"Unexpected NOR write: {name}")
        if name in phases:
            require(item["before"] == previous, f"Broken NOR image chain at {name}")
            previous = item["after"]
            require((item["j0_cluster"], item["j1_cluster"]) == clusters
                    and (item["j0_seq"], item["j1_seq"], item["fsyncs"]) == phases[name],
                    f"Unexpected journal allocation, sequence or sync count: {name}")
            cut = name == "txn_cut"
            require(item["injected"] == int(cut) and item["reason"] == "storage_closed"
                    and item["store_reason"] == ("transaction_pending" if cut else "ok"),
                    f"Invalid transaction failure or recovery state: {name}")
            require(item["seed"] == 1 and item["qrp1"] == int(name != "txn_factory")
                    and item["tombstone"] == int(name in ("txn_delete", "txn_final") or name in profiles),
                    f"Invalid migration or deletion markers: {name}")
            require(all(item[key] == 0 if unchanged else item[key] > 0
                        for key in ("programmed", "erases", "writes")), f"Invalid NOR activity: {name}")
            if name in profiles:
                deleted = name == "profile_delete"
                require(item["profile_tombstone"] == int(deleted) and item["revision"] == int(not deleted)
                        and item["nvs_reads"] == 0, f"Invalid profile tombstone, revision or NVS reads: {name}")
    snapshots = {}
    for boot, partition, profile, revision in (
            ("txn_final", "after.bin", "people.json", "4294967295"),
            ("profile_final", "profile_after.bin", "recreated.json", "1")):
        snapshot = artifact(output / partition)
        expected = chain[boot] if boot in chain else profiles[boot]
        require(snapshot["size_bytes"] == image["size_bytes"] and snapshot["sha256"] == expected["after"],
                f"Invalid NOR snapshot: {partition}")
        data = read(output / profile)
        require(data["version"] == "QRP2" and data["revision"] == revision, f"Invalid profile: {profile}")
        snapshots[boot] = dict(partition=snapshot, profile=artifact(output / profile))
    total = len(cases) + len(chain) + len(profiles)
    REPORT["wave2_mount"] = dict(**evidence, factory_only=image, evidence=artifact(report_path),
                                 fault_cases=len(faults), mount_cases=len(cases),
                                 transaction_boots=len(chain), profile_boots=len(profiles),
                                 snapshots=snapshots, total_cases=total)
    return total


def frontend():
    variants = [
        ("generic", FULL_UI, "build", "test:qwen", "Qwen UI"),
        ("realtime", RT_UI, "build:realtime", "test:realtime", "Qwen realtime UI"),
    ]
    before = {} if MODE == "frontend" else {dist: artifact(dist) for _, dist, *_ in variants}
    counts = REPORT["frontend_tests"] = {}
    if MODE not in {"fast", "compat"}:
        pnpm = ["corepack.cmd", "pnpm@10.34.10"]
        run("frontend_install", [*pnpm, "install", "--frozen-lockfile"], FRONTEND)
        run("frontend_typecheck", [*pnpm, "typecheck"], FRONTEND)
        for name, _, build, test, prefix in variants:
            run(f"frontend_build_{name}", [*pnpm, "run", build], FRONTEND)
            result = run(f"frontend_test_{name}", [*pnpm, "run", test], FRONTEND)
            found = re.findall(rf"(?m)^{prefix}: ([1-9]\d*)/([1-9]\d*) checks PASS$", result)
            require(len(found) == 1 and found[0][0] == found[0][1], f"Missing {name} UI test tally")
            counts[name] = int(found[0][0])
        REPORT["frontend_checks_passed"] = sum(counts.values())
    with step("frontend_verify"):
        for name, dist, *_ in variants:
            html = gzip.decompress(dist.read_bytes())
            require(b"qwen" in html.lower(), f"Missing Qwen UI in {name}")
            require(b"#persona" in html and b"/api/qwen/profile" in html, f"Missing {name} persona page")
            if MODE not in {"fast", "compat"}:
                require(html == dist.with_suffix("").read_bytes(), f"{name} frontend gzip mismatch")
            current = artifact(dist)
            if MODE != "frontend":
                require(before[dist] == current, f"Rebuilt {name} UI differs, review -Mode frontend output")
            REPORT["artifacts"].append(current)
        REPORT["frontend_gzip"] = artifact(FULL_UI if COMPAT else RT_UI)
        require(RT_UI.stat().st_size < FULL_UI.stat().st_size, "Realtime UI must be smaller than generic UI")


def verify_board_defaults(config):
    required = ("CODEC_ES8311_SUPPORT", "QWEN_REALTIME", "ESP_HTTPS_SERVER_ENABLE",
                "ESP_TLS_CLIENT_SESSION_TICKETS",
                "MBEDTLS_X509_CRT_WRITE_C", "ESP_CONSOLE_UART_DEFAULT", "ESP_CONSOLE_UART",
                "SPIRAM_MODE_OCT", "ESP_WS_CLIENT_SEPARATE_TX_LOCK",
                "SPIRAM_USE_MALLOC", "SPIRAM_TRY_ALLOCATE_WIFI_LWIP", "MBEDTLS_EXTERNAL_MEM_ALLOC",
                "FREERTOS_TASK_CREATE_ALLOW_EXT_MEM")
    generic = ("BT_ENABLED", "ESP_WIFI_NVS_ENABLED", "ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG",
               "ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED")
    realtime = ("QWEN_REALTIME_ONLY", "SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY", "ESP_CONSOLE_SECONDARY_NONE")
    if not COMPAT:
        required += ("SPI_FLASH_AUTO_SUSPEND", "FATFS_SECTOR_4096", "ESP_TASK_WDT_EN", "ESP_TASK_WDT_INIT")
    required += generic if COMPAT else realtime
    disabled = ("SPIRAM_XIP_FROM_PSRAM", "ESP_TLS_SERVER_SESSION_TICKETS", "ESP_CONSOLE_USB_SERIAL_JTAG",
                "ESP_TLS_INSECURE", "ESP_TLS_SKIP_SERVER_CERT_VERIFY") + (realtime if COMPAT else generic)
    missing = ["CONFIG_" + key for key in required if config.get(key) is not True]
    missing.extend("CONFIG_" + key + "=n" for key in disabled if config.get(key))
    settings = {
        "EDGE_AGENT_PROFILE": PROFILE,
        "ESP_CONSOLE_UART_NUM": 0,
        "QR_AEC_DELAY_MS": 80,
        "SPIRAM_MALLOC_ALWAYSINTERNAL": 0,
        "SPIRAM_MALLOC_RESERVE_INTERNAL": 32768,
        "ESP_WIFI_STATIC_RX_BUFFER_NUM": 6,
        "ESP_WIFI_DYNAMIC_RX_BUFFER_NUM": 16,
        "ESP_WIFI_RX_BA_WIN": 12,
        "LWIP_TCP_WND_DEFAULT": 17280,
        "LWIP_TCP_SND_BUF_DEFAULT": 17280,
        "LWIP_TCP_RECVMBOX_SIZE": 14,
        "LWIP_SNTP_MAX_SERVERS": 2,
    }
    if not COMPAT:
        settings.update(SPI_FLASH_SUSPEND_TSUS_VAL_US=50, SPI_FLASH_SUSPEND_TRS_VAL_US=50,
                        WL_SECTOR_SIZE=4096, QR_PLAYBACK_GAIN_PERCENT=35)
    missing.extend(f"CONFIG_{key}={value} (got {config.get(key)})"
                   for key, value in settings.items() if config.get(key) != value)
    if config.get("ESP_BOARD_NAME") != BOARD:
        missing.append("CONFIG_ESP_BOARD_NAME=" + BOARD)
    REPORT["verified_sdkconfig"] = {key: config.get(key) for key in (*required, *disabled, *settings)}
    require(not missing, "Missing S31 defaults: " + ", ".join(missing))


def verify_embedded_frontend(app_path):
    bundle = (FULL_UI if COMPAT else RT_UI).read_bytes()
    digest = hashlib.sha256(bundle).hexdigest()
    require(bundle and digest == REPORT["frontend_gzip"]["sha256"], "UI changed during firmware build")
    app = app_path.read_bytes()
    require((RT_UI if COMPAT else FULL_UI).read_bytes() not in app, "Unexpected second frontend in firmware")
    offset = app.find(bundle)
    require(offset >= 0, "Firmware does not contain the verified index.html.gz. "
            "Clean the IDF build directory and rerun scripts/ci.ps1 -Mode full.")
    REPORT["embedded_frontend"] = dict(offset_bytes=offset, size_bytes=len(bundle), sha256=digest)


def verify_embedded_models(app_path):
    image = app_path.read_bytes()
    require(len(image) >= 24 and image[0] == 0xe9, "Invalid ESP image header")
    pos = 24
    for _ in range(image[1]):
        require(pos + 8 <= len(image), "Truncated ESP segment header")
        _, size = struct.unpack_from("<II", image, pos)
        pos += 8 + size
        require(pos <= len(image), "Truncated ESP segment")
    ui = gzip.decompress((FULL_UI if COMPAT else RT_UI).read_bytes())
    model_counts = {}
    REPORT["embedded_models"] = model_counts
    for label in (b"Serena", b"xuxiaoqiao_v3.1"):
        require(label not in image and label not in ui, f"Unexpected legacy voice: {label!r}")
    pattern = rb"qwen[a-z0-9._-]*-(?:omni|audio)(?:-[a-z0-9._]+)*-realtime(?:-[a-z0-9._]+)*"
    for source, content in (("app", image), ("ui", ui)):
        models = re.findall(pattern, content, re.I)
        model_counts[source] = {m.decode("ascii"): models.count(m) for m in sorted(set(models))}
        require(set(models) == {b"qwen3.8-omni-flash-realtime"}, f"Unexpected realtime models in {source}")


def verify_embedded_ack(app_path):
    audio = QR / "audio"
    recordings = [(voice, "interrupt") for voice in ("Momo", "Cici", "Tina")]
    bundle = (BUILD / "esp-idf/qwen_realtime/qr_ack.bin").read_bytes()
    expected = runpy.run_path(str(audio / "pack_ack.py"))["build"](audio / "ack")
    require(bundle == expected and len(bundle) <= 61440, "Missing, stale or oversized local acknowledgments")
    require(bundle.startswith(b"QRA2") and len(bundle) >= 10, "Firmware requires three interruption prompts")
    clips = []
    pos = 10
    for (voice, event), samples in zip(recordings, struct.unpack_from("<3H", bundle, 4)):
        digest = hashlib.sha256((audio / "ack" / f"{voice}-{event}.wav").read_bytes()).hexdigest()
        require(1280 <= samples <= 19200, "Invalid acknowledgment duration")
        size = ((samples + 255) // 256) * 132
        clips.append(dict(voice=voice, event=event, samples=samples, size_bytes=size,
                          wav_sha256=digest, sha256=hashlib.sha256(bundle[pos:pos + size]).hexdigest()))
        pos += size
    require(len(clips) == 3 and pos == len(bundle), "Incomplete or trailing acknowledgment data")
    app = app_path.read_bytes()
    offset = app.find(bundle)
    require(offset >= 0, "Missing embedded acknowledgment pack")
    legacy = (audio / "qr_wake_input.pcm").read_bytes()
    sophia = (audio / "qr_wake_s31.pcm").read_bytes()
    wake, other = (legacy, sophia) if COMPAT else (sophia, legacy)
    wake_hash = hashlib.sha256(wake).hexdigest()
    require(hashlib.sha256(legacy).hexdigest() == "bc80afbd20e4509f84e044a14839678dfa1ff4ade87192d8a2273e24f105561c"
            and hashlib.sha256(sophia).hexdigest() == "744175b7acfc2e6c92dcf8034f9d22ac1cb7a4923e09ec482f291a37712194c9"
            and other not in app and app.count(wake) == 1,
            "Unexpected or mixed synthetic wake input")
    if not COMPAT:
        pcm = struct.unpack("<10240h", wake)
        require(-32768 < min(pcm) < 0 < max(pcm) < 32767, "Invalid or saturated Sophia PCM")
    wake_offset = app.find(wake)
    require(wake_offset >= 0 and wake_offset % 4 == 0, "Missing or unaligned synthetic wake input")
    REPORT["embedded_ack"] = dict(offset_bytes=offset, size_bytes=len(bundle),
                                  sha256=hashlib.sha256(bundle).hexdigest(), clip_count=len(clips),
                                  wake_input=dict(offset_bytes=wake_offset, size_bytes=len(wake),
                                                  sha256=wake_hash, samples=len(wake) // 2),
                                  clips=clips, fallback_tone_ms=80)


def verify_sr_kernels(app):
    # Entry sizes and SHA-256 from the original, unsplit ESP-SR S31 link.
    from elftools.elf.elffile import ELFFile
    expected = {
        "cfg_round": (22, "c89b0daec4ccc351239da13cb8b5941ecfdc8f2d952b833540f64db349061c33"),
        "s8_unaligned_conv2d_11cn": (2992, "4dedd894868458d83b3ef2d2f26fa96fa318c164edf9194ff3bf9f7bb4c41eac"),
        "s8_unaligned_conv2d_33cn": (24880, "bc4dbb19032bbebc1b69207d53888a2258e65435967a3dcecc27c32335f10d62"),
        "s8_unaligned_conv2d_hwcn": (5964, "bee39f5bb17949fe39fc4ceb03c08ea8b926aa46a274bbc4e549bbb114f10382"),
    }
    with (BUILD / "edge_agent.elf").open("rb") as stream:
        elf = ELFFile(stream)
        symbols = elf.get_section_by_name(".symtab")
        for key, (length, digest) in expected.items():
            matches = symbols.get_symbol_by_name("dl_esp32p4_sr_" + key)
            require(matches and len(matches) == 1, f"Missing or duplicate ESP-SR kernel: {key}")
            symbol = matches[0]
            section = elf.get_section(symbol["st_shndx"])
            pos = symbol["st_value"] - section["sh_addr"]
            block = section.data()[pos:pos + length]
            require(symbol["st_size"] == length and hashlib.sha256(block).hexdigest() == digest
                    and block in app, f"ESP-SR kernel mismatch: {key}")
    REPORT["sr_kernels"] = {key: dict(size_bytes=n, sha256=h) for key, (n, h) in expected.items()}


def verify_embedded_wake(app_path):
    bundle = (BUILD / "esp-idf/qwen_realtime/qr_mn7.z").read_bytes()
    app = app_path.read_bytes()
    offset = app.find(bundle)
    require(offset >= 0 and len(bundle) > 8, "Missing embedded MultiNet7 image")
    digest = hashlib.sha256(bundle).hexdigest()
    require(hashlib.sha256(app[offset:offset + len(bundle)]).hexdigest() == digest, "Wake image hash mismatch")
    size, packed = struct.unpack_from("<II", bundle)
    require(0 < size <= (3 if COMPAT else 4) * 1024 * 1024 and 0 < packed < len(bundle) - 8,
            "Invalid wake image size")
    require(bundle[8 + packed:] == (ESP_SR / "LICENSE").read_bytes(), "Missing ESP-SR license")
    stream = zlib.decompressobj()
    raw = stream.decompress(bundle[8:8 + packed], size + 1)
    require(stream.eof and not stream.unused_data and len(raw) == size, "Wake model length mismatch")
    source = ESP_SR / "model/multinet_model"
    expected = {f"mn7_cn/{p.name}": p.read_bytes() for p in (source / "mn7_cn").iterdir() if p.is_file()}
    directories = {"mn7_cn", "fst"}
    phrases = ["deng yi xia", "zan ting", "ting yi xia"]
    if COMPAT:
        phrases.insert(0, "da xiao jie")
    else:
        verify_sr_kernels(app)
        directories.add("wn10_sophia")
        wn = ESP_SR / "model/wakenet_model/wn10_sophia"
        for filename in ("wn10_data_p1", "wn10_data_p2", "_MODEL_INFO_p1", "_MODEL_INFO_p2"):
            expected["wn10_sophia/" + filename] = (wn / filename).read_bytes()
    commands = [dict(id=i, phrase=phrase) for i, phrase in enumerate(phrases, 1)]
    text = "".join(f"{c['id']},{c['phrase']}\n" for c in commands).encode("ascii") + b"\0"
    expected["fst/commands_cn.txt"] = text.ljust((len(text) + 3) & ~3, b"\0")
    count_dirs = struct.unpack_from("<I", raw)[0]
    require(count_dirs == len(directories), "Unexpected wake model count")
    pos, ranges, hashes = 4, [], {}
    for _ in range(count_dirs):
        model, count = struct.unpack_from("<32sI", raw, pos)
        pos += 36
        name = model.rstrip(b"\0").decode("ascii")
        require(name in directories and 0 < count <= len(expected), "Invalid model directory")
        directories.remove(name)
        for _ in range(count):
            filename, start, length = struct.unpack_from("<32sII", raw, pos)
            pos += 40
            key = name + "/" + filename.rstrip(b"\0").decode("ascii")
            require(key in expected and start + length <= size, f"Unknown or truncated wake asset: {key}")
            if not COMPAT and key in {"wn10_sophia/wn10_data_p1", "wn10_sophia/wn10_data_p2",
                                      "mn7_cn/mn7_data", "mn7_cn/mn7_index"}:
                require(start % 16 == 0, f"Unaligned model data: {key}")
            data = raw[start:start + length]
            require(data == expected.pop(key), f"Wake asset mismatch: {key}")
            hashes[key] = hashlib.sha256(data).hexdigest()
            ranges.append((start, start + length))
    for start, end in sorted(ranges):
        require(start == pos, "Overlapping or incomplete wake model data")
        pos = end
    require(not expected and pos == size, "Incomplete embedded wake model")
    REPORT["embedded_wake"] = dict(offset_bytes=offset, size_bytes=len(bundle), sha256=digest,
                                   compressed_bytes=packed, uncompressed_bytes=size,
                                   commands=commands,
                                   uncompressed_sha256=hashlib.sha256(raw).hexdigest(), files=hashes)


def verify_wave4_build(objects, symbols, commands):
    # Check allocated code, not just archives, discarded sections or cross references.
    dedicated = {QR / "config/qr_memory.c", QR / "config/qr_volume.c", QR / "net/qr_tool_action.c",
                 QR / "net/qr_probe.c", QR / "lua/qr_weather.c", QR / "qr_indicator.c", *QR.glob("qr_indicator*.c")}
    wave_objects = {("qwen_realtime", src.name + ".obj") for src in dedicated}
    wave_symbols = {"qr_memory_id", "qr_memory_mutate", "qr_persona_refresh", "qr_action_parse", "qr_action_run",
                    "qr_volume_init", "qr_volume_get", "qr_volume_set_guarded", "qr_volume_poll",
                    "qr_indicator_start", "qr_indicator_network", "qr_indicator_voice", "qr_indicator_wake",
                    "qr_light_transmit", "qr_time_mark_synced", "qr_probe_connection", "qr_probe_voice_active",
                    "qr_service_apply_wake", "qr_service_settings", "qr_audio_set_voice",
                    "qr_weather_query", "qr_lua_run_weather", "qr_farewell_transmit", "qr_city_normalize",
                    "qr_wake_guard_set", "qr_indicator_guard_pulse"}
    required = wave_symbols | {"esp_netif_sntp_init", "esp_netif_sntp_start"}
    checks = REPORT["runtime"]["wave4"] = dict(enabled=not COMPAT, symbols=sorted(symbols & required),
                                               objects=sorted(obj for _, obj in objects & wave_objects))
    if COMPAT:
        require(not objects & wave_objects and not symbols & wave_symbols, "Wave 4 linked in compat firmware")
    else:
        wave_objects.update(("qwen_realtime", name + ".c.obj") for name in
                            ("qr_audio", "qr_audio_dsp", "qr_cache", "qr_greeting", "qr_light", "qr_net"))
        require(wave_objects <= objects, f"Missing Wave 4 objects: {sorted(wave_objects - objects)}")
        require(required <= symbols, f"Missing Wave 4 entry points: {sorted(required - symbols)}")
        require(not any(c == "cap_files" or obj == "http_server_files_api.c.obj" for c, obj in objects),
                "Dormant file APIs linked in realtime firmware")

    main = APP / "main"
    http = COMPONENTS / "http_server"
    qr_consumers = {main.name, QR.name, http.name}
    consumers = qr_consumers | {STORE.name, "engine", "skill_registry"}
    expected = {main / ("main.c" if COMPAT else "realtime_main.c"), QR / "qwen_realtime.c",
                http / "http_server_qwen_api.c"}
    if not COMPAT:
        expected.update(dedicated | {STORE / "data_store.c", QR / "lua/qr_lua.c",
                                     COMPONENTS / "engine/caps/engine_caps.c",
                                     COMPONENTS / "skill_registry/manifest.c"})
    compiled = set()
    for entry in commands:
        src = Path(entry["directory"]) / entry["file"]
        if src.suffix != ".c":
            continue
        cmd = entry["command"].replace("\\", "/")
        # main also owns claw_paths.c outside its source directory.
        target = Path(entry["output"]).parts
        owner = target[1] if len(target) > 1 and target[0] == "esp-idf" else None
        require(COMPAT or owner != "cap_files", "cap_files compiled in realtime firmware")
        if owner not in consumers and "S31_WAVE4" not in cmd:
            continue
        flags = re.findall(r'(?<!\S)(-[DU]\s*S31_WAVE4(?:=[^\s"]*)?)(?=\s|"|$)', cmd)
        enabled = owner in consumers and not COMPAT
        require(flags == (["-DS31_WAVE4=1"] if enabled else []), f"Wrong S31_WAVE4 flags: {src} {flags}")
        if owner not in consumers:
            continue
        compiled.add(src)
        if enabled and owner in qr_consumers:
            for directory in ("include", "config"):
                path = re.escape((QR / directory).as_posix())
                require(re.search(rf'(?:^|\s)-I\s*"?{path}"?(?=\s|$)', cmd, re.I),
                        f"Missing Qwen {directory} include path for {src}")
    checks.update(compiled_units=len(compiled), dedicated_units=sorted(src.name for src in compiled & dedicated))
    require(expected <= compiled, f"Missing compile commands: {sorted(map(str, expected - compiled))}")
    if COMPAT:
        require(not compiled & dedicated, "Wave 4 sources compiled in compat firmware")
    else:
        require(http / "http_server_files_api.c" not in compiled, "Files API compiled in realtime firmware")


def verify_compile_commands(commands):
    # The managed library exports LUA_32BITS publicly. Check each consumer,
    # including sources added after this list of mandatory units was written.
    database = BUILD / "compile_commands.json"
    expected = {LUA / f"{unit}.c" for unit in LUA_UNITS} | {QR / "lua/qr_lua.c"}
    expected.update(src for directory in ENGINE_DIRS for src in (ENGINE / directory).glob("*.c"))
    checked, invalid, board = set(), [], set()
    for entry in commands:
        source = Path(entry["directory"]) / entry["file"]
        if source.suffix != ".c":
            continue
        command = entry["command"].replace("\\", "/")
        if source.is_relative_to(QR) and "/board_profile/include" in command:
            board.add(source.name)
        if source in expected or "/espressif__lua/lua" in command:
            checked.add(source)
            defines = ["LUA_32BITS=1"]
            if source.is_relative_to(LUA):
                defines.append("LUAI_MAXCCALLS=32")
            for define in defines:
                key = define.split("=")[0]
                flags = re.findall(rf'(?<!\S)(-[DU]\s*{key}(?:=[^\s"]*)?)(?=\s|"|$)', command)
                if flags != ["-D" + define]:
                    invalid.append(dict(source=str(source), expected=define, flags=flags))
    missing = sorted(str(src) for src in expected - checked)
    REPORT["runtime"].update(lua_abi=dict(lua_32bits=1, luai_maxccalls=32, checked_units=len(checked),
                                          missing=missing, invalid=invalid, database=artifact(database)),
                             board_profile_consumers=sorted(board))
    require(not missing and not invalid, f"Inconsistent Lua ABI: missing={missing}, invalid={invalid}")
    require("qr_light.c" in board, "Missing board_profile include path for qr_light.c")


def verify_runtime():
    # LOAD lines include every archive seen by ld. Only count allocated, nonempty
    # input sections from the memory map, excluding discarded and debug sections.
    data = (BUILD / "edge_agent.map").read_text(encoding="utf-8", errors="replace")
    header, sections = data.split("Linker script and memory map", 1)
    sections = sections.split("Cross Reference Table", 1)[0]
    # Debug input sections can also have nonzero offsets. Only addresses
    # within actual target memory regions establish a linked object.
    regions = [(int(base, 16), int(base, 16) + int(length, 16)) for base, length in re.findall(
        r"(?m)^\w+_seg\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)", header.split("Memory Configuration")[-1])]
    require(regions, "Missing memory regions in S31 link map")
    require("_binary_qr_probe_" not in sections, "Unexpected diagnostic PCM in firmware")
    objects = set()
    for addr, size, component, obj in re.findall(
            r"0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+esp-idf/([^/]+)/[^/(\s]+\.a\(([^)]+)\)", sections):
        if int(size, 16) and any(lo <= int(addr, 16) < hi for lo, hi in regions):
            objects.add((component, obj))
    linked = sorted({component for component, _ in objects})
    require({"main", "qwen_realtime", "http_server", "app_config"} <= set(linked),
            "Incomplete runtime link map")
    http_objects = sorted(obj for component, obj in objects if component == "http_server")
    legacy = [name for name in linked if (COMPAT or name != "espressif__lua") and name.startswith(
        ("app_claw", "cap_", "lua_", "espressif__lua", "claw_core", "claw_manager", "claw_skill",
         "claw_memory", "claw_endpoint", "claw_event_router", "claw_cap", "bt", "esp_ble"))]
    legacy.extend(obj for obj in http_objects if re.match(
        r"http_server_(capabilities|config_api|files|lua|wechat|webim)", obj))
    # The compat secondary VFS also pulls in helpers from usb_serial_jtag.c.
    # Check actual driver entry points, not just the presence of its archive.
    driver = {"usb_serial_jtag_driver_install", "usb_serial_jtag_read_bytes", "usb_serial_jtag_write_bytes"}
    symbols = {name for addr, name in re.findall(
        r"(?m)^[ \t]+0x([0-9a-f]+)[ \t]+((?:usb_serial_jtag_|qr_|esp_netif_sntp_)\w+)[ \t]*$", sections)
        if any(lo <= int(addr, 16) < hi for lo, hi in regions)}
    present = symbols & driver
    REPORT["runtime"] = dict(profile=PROFILE, linked_components=linked, usb_driver_symbols=sorted(present),
                             http_objects=http_objects, legacy_code=legacy)
    commands = read(BUILD / "compile_commands.json")
    verify_wave4_build(objects, symbols, commands)
    skill_objects = {("qwen_realtime", name) for name in
                     ("qr_lua.c.obj", "qr_skills.c.obj", "qr_script_store.c.obj", "qr_weather.c.obj")}
    if COMPAT:
        require(not present and {"control_plane", "skill_registry"}.isdisjoint(linked)
                and ("data_store", "catalog.c.obj") not in objects,
                "Wave 3 control, skill registry or native USB driver active in generic runtime")
        require(skill_objects.isdisjoint(objects), "Realtime Lua in generic runtime")
        require({"app_claw", "claw_core", "espressif__lua", "claw_skill", "cap_llm_config"} <= set(linked),
                "Incomplete generic runtime")
        require("http_server_webim_api.c.obj" in http_objects, "Missing generic WebIM API")
    else:
        require(not legacy, f"Legacy code in realtime firmware: {legacy}")
        lua_objects = {obj for component, obj in objects if component == "espressif__lua"}
        REPORT["runtime"]["lua_objects"] = sorted(lua_objects)
        require(skill_objects <= objects and
                {"lapi.c.obj", "lstate.c.obj", "lparser.c.obj", "lvm.c.obj"} <= lua_objects,
                "Missing realtime Lua interpreter")
        extra = lua_objects - {f"{unit}.c.obj" for unit in LUA_UNITS}
        require(not extra, f"Unexpected realtime Lua libraries: {sorted(extra)}")
        require(("main", "realtime_main.c.obj") in objects, "Missing realtime entry point")
        for obj in ("s31_runtime.c.obj", "realtime_control.c.obj", "realtime_control_platform.c.obj",
                    "realtime_lua_commands.c.obj", "realtime_lua_cli.c.obj"):
            require(("main", obj) in objects, f"Missing realtime Lua CLI object: {obj}")
        missing = {"engine", "data_store", "s31_json"} - set(linked)
        require(not missing, f"Missing Wave 2 components in link map: {sorted(missing)}")
        wave3 = {("control_plane", name + ".c.obj") for name in ("ctrl_link", "ctrl_usb", "ctrl_wire", "ctrl_diag")}
        wave3.update({("skill_registry", "skill_registry.c.obj"), ("skill_registry", "manifest.c.obj"),
                      ("data_store", "catalog.c.obj"), ("esp_driver_usb_serial_jtag", "usb_serial_jtag.c.obj")})
        require(wave3 <= objects, f"Missing Wave 3 objects in link map: {sorted(wave3 - objects)}")
        require(present == driver, f"Missing native USB driver entry points: {sorted(driver - present)}")
        for obj in ("qr_transport.c.obj", "qr_voice_job.c.obj"):
            require(("qwen_realtime", obj) in objects, f"Missing realtime network object: {obj}")
        verify_compile_commands(commands)
    require("http_server_qwen_api.c.obj" in http_objects, "Missing realtime provisioning")
    for obj in ("qr_protocol.c.obj", "qr_update.c.obj", "qr_persona.c.obj", "qr_profile.c.obj", "qr_profile_nvs.c.obj"):
        require(("qwen_realtime", obj) in objects, f"Missing realtime dialogue object: {obj}")


def static_psram(elf):
    # Only actual NOLOAD data consumes physical PSRAM. ld.ext_ram.sections also
    # emits a virtual-address placeholder (.ext_ram.dummy) which must be ignored.
    sections = {}
    for name in (".ext_ram.bss", ".ext_ram_noinit"):
        section = elf.get_section_by_name(name)
        if section is None or not section["sh_size"]:
            continue
        require(section["sh_type"] == "SHT_NOBITS" and section["sh_flags"] & 2, f"Invalid {name}")
        sections[name] = section["sh_size"]
    REPORT["static_psram"] = dict(source="ELF allocated NOLOAD sections", sections_bytes=sections,
                                   used_bytes=sum(sections.values()))
    if COMPAT:
        require(not sections, "Generic profile unexpectedly reserves static PSRAM")
    else:
        require(sections.get(".ext_ram.bss", 0) > 0, "Realtime ELF must place nonempty .ext_ram.bss in PSRAM")


def realtime_allocation_sizes():
    # The host ABI has wider pointers. Resolve these allocation types from
    # the linked RISC-V ELF, not from a host sizeof or source-code estimates.
    from elftools.elf.elffile import ELFFile

    wanted = {"qr_net.c": {"net_t", "buffers_t", "qr_rx_pool_t"}, "qr_audio.c": {"qr_audio"},
              "qr_cache.c": {"qr_cache_bank_t"}, "qr_greeting.c": {"qr_greeting_capture_t"},
              "qr_lua.c": {"run_t"}, "qr_weather.c": {"weather_job_t"},
              "realtime_lua_cli.c": {"control_session_t"},
              "realtime_control.c": {"control_session_t"}, "ctrl_link.c": {"ctrl_link"},
              "skill_registry.c": {"skill_snapshot", "bundle_t", "authority_t", "catalog_t", "work_t"},
              "data_store.c": {"request_t"}}
    expected = set.union(*wanted.values())
    sizes = {}
    update_bytes = None
    with (BUILD / "edge_agent.elf").open("rb") as stream:
        elf = ELFFile(stream)
        static_psram(elf)
        if COMPAT:
            return
        require(elf.has_dwarf_info(strict=True), "Missing target DWARF")
        for cu in elf.get_dwarf_info(relocate_dwarf_sections=False).iter_CUs():
            top = cu.get_top_DIE()
            unit = top.attributes.get("DW_AT_name")
            if not unit:
                continue
            source = Path(unit.value.decode("utf-8", errors="replace")).name
            if source not in wanted:
                continue
            for die in top.iter_children():
                if die.tag not in {"DW_TAG_typedef", "DW_TAG_structure_type"}:
                    continue
                attr = die.attributes.get("DW_AT_name")
                key = attr.value.decode("ascii", errors="replace") if attr else ""
                if key not in wanted[source]:
                    continue
                definition = die.get_DIE_from_attribute("DW_AT_type") if die.tag == "DW_TAG_typedef" else die
                size = definition.attributes.get("DW_AT_byte_size")
                if size:
                    sizes[key] = size.value
                if key == "buffers_t":
                    for field in definition.iter_children():
                        name = field.attributes.get("DW_AT_name")
                        if not name or name.value != b"update":
                            continue
                        array = field.get_DIE_from_attribute("DW_AT_type")
                        require(array.tag == "DW_TAG_array_type", "buffers_t.update must be an array")
                        element = array.get_DIE_from_attribute("DW_AT_type")
                        dimension, = array.iter_children()
                        update_bytes = (dimension.attributes["DW_AT_upper_bound"].value + 1) * (
                            element.attributes["DW_AT_byte_size"].value)
            if sizes.keys() == expected:
                break
    require(sizes.keys() == expected, f"Incomplete target allocation types: {sizes}")
    require(update_bytes == 24 * 1024, f"Expected 24 KiB buffers_t.update, got {update_bytes} B")
    # Keep the voice path subtotals comparable when provisioning is unavailable.
    # N and W are obtained from DSP libraries at runtime, not from the linker.
    n, w = 512, 512
    # allocate_scratch() ends with the pre-AEC reference snapshot (turn_ref).
    scratch = sum((2 * count + 15) & ~15 for count in (w, 2 * n, n, 512, 384, 256, 512, n))
    # The 40-frame conversation window reuses the larger wake ring.
    wake_frames = 128
    delay_ms = REPORT["verified_sdkconfig"]["QR_AEC_DELAY_MS"]
    internal = {"net_t": sizes["net_t"], "struct qr_audio": sizes["qr_audio"], "rx_stack": 8192}
    resident = {
        "buffers_t": sizes["buffers_t"], "wake_models": REPORT["embedded_wake"]["uncompressed_bytes"],
        "wakenet_frame_max": 2 * 1024,
        "qr_cache_bank_t": sizes["qr_cache_bank_t"],
        "playback_pcm": 2 * 24000 * 16, "uplink_pcm": 2 * 512 * wake_frames, "standby_pcm": 2 * 8000,
        "reference_pcm": 2 * (16000 * delay_ms // 1000 + n + 256), "scratch_pcm": scratch,
        "play_stack": 4096, "mic_stack": 6144, "wake_stack": 12288, "tx_stack": 5120,
    }
    # The single published clip stays readable while the current WSS response
    # is being validated. Include the temporary candidate in the active peak.
    active = {"qr_rx_pool_t": sizes["qr_rx_pool_t"],
              "qr_greeting_capture_t": sizes["qr_greeting_capture_t"]}
    # Each frozen bundle can hold 12 KiB of aggregate source plus one NUL
    # per script/library. Retained snapshots may share bundles or authorities.
    max_bundle = sizes["bundle_t"] + 12 * 1024 + 1 + 4
    REPORT["realtime_allocations"] = dict(
        source="Selected dynamic requests only. Target types from ELF DWARF, WakeNet and MN7 from bundle, "
               "rings and task stack requests from qr_audio.c and qr_net.c. Not runtime heap usage.",
        assumptions=dict(aec_feed_N_samples=n, wake_W_samples=w, uplink_allocated_frames=wake_frames, playback_seconds=16,
                         playback_fallback_seconds=12, delay_ms=delay_ms),
        excludes="Voice subtotals exclude static sections, portal stacks, DMA, allocator overhead, "
                 "task control blocks, queues, network and DSP internals, Lua skills and the USB CLI",
        psram_update_bytes_included_in_buffers_t=update_bytes,
        lua_cli_requests=dict(
            source="realtime_lua_cli.c and ctrl_usb.c. Link (including queues) and session from target ELF "
                   "DWARF. Stacks and driver ring requests from source, separate from voice subtotals.",
            psram_session_bytes=sizes["control_session_t"], task="ctrl_cmd", psram_stack_bytes=32768,
            psram_link_bytes=sizes["ctrl_link"],
            psram_resident_bytes=sizes["ctrl_link"] + sizes["control_session_t"] + 32768,
            internal_stack_bytes=dict(ctrl_rx=6144, ctrl_tx=4096),
            driver_ring_payload_bytes=dict(rx=8192, tx=1024),
            excludes="USB driver metadata, task control blocks, allocator overhead and dynamic allocations "
                     "for JSON parsing, FAT mounting, wear levelling and file operations"),
        registry_psram_requests=dict(
            source="Target ELF DWARF. Per-allocation sizes, separate from voice and USB. "
                   "Snapshot estimate assumes 13 distinct maximum bundles and authorities. "
                   "Excludes retained snapshots, compiler heap and allocator overhead.",
            snapshot_bytes=sizes["skill_snapshot"], authority_bytes=sizes["authority_t"],
            bundle_header_bytes=sizes["bundle_t"], max_bundle_bytes=max_bundle,
            max_single_snapshot_bytes=sizes["skill_snapshot"] + 13 * (max_bundle + sizes["authority_t"]),
            registration_workspace_bytes=sizes["work_t"], list_workspace_bytes=sizes["catalog_t"],
            max_script_manifest_request_bytes=sizes["request_t"] + 12 * 1024 + 1024),
        lua_skill_requests=dict(
            source="qr_lua.c run_t on the permanent engine voice stack. Source and arguments are borrowed. "
                   "Separate from voice subtotals. Excludes allocator overhead.",
            run_context_bytes=sizes["run_t"], source_limit_bytes=12 * 1024,
            psram_stack_bytes=32 * 1024, psram_heap_limit_bytes=128 * 1024),
        weather_requests=dict(
            source="Single-flight qr_weather.c worker, separate from voice subtotals. "
                   "Job size from ELF DWARF. Excludes task metadata, TLS, HTTP, JSON and allocator overhead.",
            internal_job_bytes=sizes["weather_job_t"], internal_stack_bytes=8192,
            psram_body_bytes=4097),
        portal_stack_requests=dict(
            source="http_server_core.c and http_server_qwen_tls.c, separate from voice subtotals",
            http_bytes=5120, http_preferred="PSRAM", http_alternative="internal",
            http_condition="One stack only. Internal if largest available PSRAM block is too small.",
            https_internal_bytes=12288, https_condition="Only while HTTPS is running"),
        i2s_dma_payload=dict(
            source="qr_audio_board.c stereo PCM16. Separate from voice subtotals, excludes descriptors and padding",
            descriptors_per_direction=6, frames_per_descriptor=256, bytes_per_frame=4,
            internal_tx_bytes=6 * 256 * 4, internal_rx_bytes=6 * 256 * 4),
        internal_resident_bytes=internal, internal_active_only_bytes={"ws_stack": 6144},
        psram_resident_bytes=resident, psram_active_only_bytes=active,
        psram_standby_estimate_bytes=sum(resident.values()),
        psram_conversation_estimate_bytes=sum(resident.values()) + sum(active.values()),
        psram_fallback_reduction_bytes=2 * 24000 * 4)
    require(0 < sizes["buffers_t"] < sizes["qr_rx_pool_t"] < 1024 * 1024,
            "Realtime RX pool no longer fits reserved PSRAM headroom")


def resource_budget(flash_bytes):
    diram = next(row for row in REPORT["static_memory"]["layout"] if row["name"] == "DIRAM")
    app = REPORT["app"]
    total = sum(item["size_bytes"] for item in REPORT["flash_images"])
    metrics = dict(app_bytes=app["size_bytes"], diram_bytes=diram["used"], flash_images_bytes=total)
    REPORT["resource_budget"] = dict(
        baseline=BASELINE, current=metrics,
        saved_bytes={key: BASELINE[key] - value for key, value in metrics.items()},
        app_slot_percent=round(100 * app["size_bytes"] / app["partition_bytes"], 2),
        static_diram_percent=round(100 * diram["used"] / diram["total"], 2),
        flash_images_percent=round(100 * total / flash_bytes, 2))
    realtime_allocation_sizes()
    if not COMPAT:
        warning = metrics["app_bytes"] * 100 >= 80 * app["partition_bytes"]
        limit = WAVE1_BASE["diram_bytes"] + 24 * 1024
        REPORT["resource_budget"].update(
            partition=app["partition"], warning_app_slot_percent=80, app_slot_warning=warning,
            max_diram_bytes=limit, room_to_95_bytes=app["partition_bytes"] * 95 // 100 - metrics["app_bytes"],
            min_free_bytes=262 * 1024, free_bytes=app["partition_bytes"] - metrics["app_bytes"],
            max_app_slot_percent=95, wave1_reference=WAVE1_BASE,
            delta_from_wave1={k: metrics[k] - WAVE1_BASE[k] for k in ("app_bytes", "diram_bytes")},
            wave2_reference=WAVE2_BASE,
            delta_from_wave2={k: metrics[k] - WAVE2_BASE[k] for k in ("app_bytes", "diram_bytes")},
            wave3_reference=WAVE3_BASE,
            delta_from_wave3={k: metrics[k] - WAVE3_BASE[k] for k in ("app_bytes", "diram_bytes")},
            room_to_85_bytes=app["partition_bytes"] * 85 // 100 - metrics["app_bytes"])
        if warning:
            print(f"WARNING: ota_0 at {REPORT['resource_budget']['app_slot_percent']}% (threshold 80%)")
        require(metrics["app_bytes"] * 100 <= 95 * app["partition_bytes"], "Realtime OTA slot exceeds 95%")
        require(app["partition_bytes"] - metrics["app_bytes"] >= 262 * 1024, "Realtime OTA headroom below 262 KiB")
        require(metrics["diram_bytes"] <= limit, f"Realtime DIRAM {metrics['diram_bytes']} exceeds {limit} B")
        require(total < BASELINE["flash_images_bytes"], "No total image saving over full firmware")
        require(metrics["diram_bytes"] <= BASELINE["diram_bytes"], "Static DIRAM exceeds full firmware")
    else:
        free = app["partition_bytes"] - metrics["app_bytes"]
        REPORT["resource_budget"].update(min_free_bytes=COMPAT_FREE, free_bytes=free)
        require(free >= COMPAT_FREE, f"Compat OTA headroom {free} B below {COMPAT_FREE} B")


def inspect_build():
    project = read(BUILD / "project_description.json")
    config = read(BUILD / "config/sdkconfig.json")
    require(project["target"] == TARGET and project["git_revision"] == "v6.1.1", "Wrong target or IDF")
    require(Path(project["config_file"]).resolve() == SDKCONFIG.resolve(), "Wrong SDKCONFIG path")
    verify_board_defaults(config)
    with step("verify_runtime"):
        verify_runtime()
    REPORT.update(target=TARGET, board=BOARD, idf_version=project["git_revision"])
    size_file = CI / "size.json"
    size_file.unlink(missing_ok=True)
    run("idf_size", [PY, "-m", "esp_idf_size", "--format", "json2", "--output-file", size_file,
                     BUILD / "edge_agent.map"], APP)
    REPORT["static_memory"] = read(size_file)
    require(REPORT["static_memory"]["layout"], "Missing memory layout")
    args = read(BUILD / "flasher_args.json")
    require(args["extra_esptool_args"]["chip"] == TARGET, "Wrong flash target")
    require(args["extra_esptool_args"]["stub"] is False, "Expected no-stub flash mode")
    files = args["flash_files"]
    expected = INSTALL_IMAGES.copy()
    if COMPAT:
        expected.update({"0xa20000": "system.bin", "0xcaa000": "storage.bin"})
    require(files == expected, f"Unexpected {PROFILE} flash list: {files}")
    lines = (BUILD / "flash_args").read_text(encoding="utf-8").splitlines()
    require(sorted(lines[0].split()) == sorted(args["write_flash_args"]), "Flash settings differ")
    require([line.split() for line in lines[1:] if line.strip()] == list(map(list, files.items())),
            "Flash image list differs")
    for path in files.values():
        require(re.fullmatch(r"[\w./-]+\.bin", path) and ".." not in Path(path).parts
                and not Path(path).is_absolute() and (BUILD / path).resolve().is_relative_to(BUILD.resolve()),
                f"Invalid image path: {path}")
    for key, offset in (("bootloader", "0x2000"), ("partition-table", "0x9000"),
                        ("otadata", "0x10000"), ("app", "0x20000")):
        require(args[key]["offset"] == offset and files[offset] == args[key]["file"], f"Incorrect {key}")
    table = (BUILD / args["partition-table"]["file"]).read_bytes()
    require(hashlib.sha256(table).hexdigest() == TABLE_SHA256 and args["flash_settings"]["flash_size"] == "16MB",
            "S31 16 MiB partition layout changed")
    parts = REPORT["partitions"] = []
    flash_bytes = 16 * 1024 * 1024
    previous_end = 0xa000
    for pos in range(0, len(table), 32):
        magic, kind, subtype, offset, size, label, _ = struct.unpack_from("<HBBII16sI", table, pos)
        if magic in (0xebeb, 0xffff):
            break
        require(magic == 0x50aa and size and previous_end <= offset and offset + size <= flash_bytes,
                "Invalid or overlapping ESP partition")
        previous_end = offset + size
        parts.append(dict(label=label.rstrip(b"\0").decode(), offset=offset, size_bytes=size,
                          type=kind, subtype=subtype))
    app = next(p for p in parts if p["type"] == 0 and p["offset"] == int(args["app"]["offset"], 0))
    require(app["label"] == "ota_0" and app["size_bytes"] == 5 * 1024 * 1024, "Expected 5 MiB ota_0")
    app_path = BUILD / args["app"]["file"]
    binary = artifact(app_path)
    with step("verify_embedded_wake"):
        verify_embedded_wake(app_path)
    with step("verify_embedded_ack"):
        verify_embedded_ack(app_path)
    with step("verify_embedded_models"):
        verify_embedded_models(app_path)
    with step("verify_embedded_frontend"):
        verify_embedded_frontend(app_path)
    REPORT["app"] = dict(**binary, partition=app["label"], partition_bytes=app["size_bytes"],
                         free_bytes=app["size_bytes"] - binary["size_bytes"])
    require(REPORT["app"]["free_bytes"] >= 0, "App partition overflow")
    images = REPORT["flash_images"] = []
    previous_end = 0
    for base, path in sorted(files.items(), key=lambda pair: int(pair[0], 0)):
        start = int(base, 0)
        item = artifact(BUILD / path)
        if path in ("system.bin", "storage.bin"):
            require(item["size_bytes"] == next(p["size_bytes"] for p in parts if p["offset"] == start),
                    f"Unexpected filesystem image size: {path}")
        end = start + item["size_bytes"]
        require(previous_end <= start and end <= flash_bytes, f"Image out of range: {path}")
        previous_end = end
        if base in ("0x2000", "0x9000"):
            require(end <= (0x9000 if base == "0x2000" else 0xa000), f"System image overflow: {path}")
        else:
            require(any(p["offset"] == start and p["size_bytes"] >= item["size_bytes"] for p in parts),
                    f"Partition missing or too small: {path}")
        REPORT["artifacts"].append(item)
        images.append(dict(offset=base, path=path, sha256=item["sha256"], size_bytes=item["size_bytes"]))
    if not COMPAT:
        # No fixed address for an in-service device. The active slot must
        # be established on that device before choosing the upgrade target.
        upgrade = [dict(path=item["path"], size_bytes=item["size_bytes"], sha256=item["sha256"])
                   for item in images if item["path"] == "edge_agent.bin"]
        require(len(upgrade) == 1 and upgrade[0]["sha256"] == binary["sha256"], "Invalid app-only upgrade")
        REPORT["upgrade_images"] = upgrade
    with step("resource_budget") as entry:
        resource_budget(flash_bytes)
        if not COMPAT:
            budget = REPORT["resource_budget"]
            entry.update(warnings=int(budget["app_slot_warning"]),
                         summary=f"ota_0 {budget['app_slot_percent']}%, DIRAM {budget['current']['diram_bytes']} B")
    return [*files.values(), "flash_args", "flasher_args.json"]


def package(names):
    require(sorted(names) == sorted([*INSTALL_IMAGES.values(), "flash_args", "flasher_args.json"])
            and [item["path"] for item in REPORT["upgrade_images"]] == ["edge_agent.bin"],
            "Unexpected package input (DATA and factory images are forbidden)")
    stem = f"esp-claw-{TARGET}-{VERSION or REPORT['git_head'][:10]}-{time.time_ns()}"
    folder = CI / "packages" / stem
    folder.mkdir(parents=True)
    for name in names:
        path = folder / name
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(BUILD / name, path)
        require(artifact(path)["sha256"] == artifact(BUILD / name)["sha256"], f"Copy mismatch: {name}")
    for image in REPORT["flash_images"]:
        require(artifact(folder / image["path"])["sha256"] == image["sha256"], "Image changed after validation")
    manifest = {k: REPORT[k] for k in ("project", "target", "board", "idf_version", "git_head",
                                      "git_dirty", "timestamp", "flash_images", "embedded_wake", "embedded_ack",
                                      "embedded_models", "embedded_frontend", "resource_budget",
                                      "static_psram", "realtime_allocations", "upgrade_images")}
    manifest.update(profile=REPORT["runtime"]["profile"],
                    app_partition={key: REPORT["app"][key] for key in
                                   ("partition", "partition_bytes", "size_bytes", "free_bytes")})
    save(folder / "RELEASE.json", dict(manifest, version=VERSION or None))
    (folder / "README.txt").write_text(
        "ESP32-S31-Function-CoreBoard-1 (ES8311), ESP-IDF v6.1.1\n"
        "First install only. This writes the bootloader, partition table, OTA selection and ota_0.\n"
        "Back up first. No SYSTEM, DATA or NVS images are included.\n"
        "For upgrades use only RELEASE.json upgrade_images after backing up and identifying the inactive OTA slot.\n"
        "Never use the first-install flash_args or storage_factory.bin on an existing device.\n"
        "RELEASE.json reports linked static memory and selected allocation estimates, not measured runtime heap usage.\n"
        "Extract all files. From this directory in the IDF shell, replace COMx with your port:\n"
        'python -m esptool --chip esp32s31 --port COMx --no-stub write-flash "@flash_args"\n'
        "Connect to the device hotspot (default esp-claw-XXXXXX) and open https://192.168.4.1/#wifi\n"
        "Compare the browser certificate SHA-256 fingerprint with UART0 (115200 baud). "
        "USB Serial/JTAG is reserved for control commands.\n"
        "After checking the certificate, enter Wi-Fi settings, the model address and its matching Bailian API key.\n"
        "核对证书后，填写 Wi-Fi、模型地址和匹配的百炼 API Key。可填业务空间 ID、北京专属域名或完整 WSS 地址。\n"
        "设备自动补齐固定模型 qwen3.8-omni-flash-realtime。原公共地址须改为专属地址，换主机须重填 Key。\n"
        "从配网页进入“人设与记忆”。音色、断句、待机时长和人设在下次唤醒生效，换音色不换档案。\n"
        "“自定义”下手动选档，保存后下次唤醒生效。档案保存在设备上，当前档案会随会话背景发给百炼。\n"
        "访客不发送私人档案。管理页无需登录，仅在可信隔离网络使用，勿在档案中填写敏感信息。\n"
        "首次启用、切换服务开关、更换主机或 Key 及更改 Wi-Fi 需重启。可在联网空闲时测试连接。待机时只做本地唤醒识别，不上传麦克风音频。\n"
        "所有音色统一说“Sophia”唤醒，可以直接接着说。若停顿，千问会用所选音色自然回应。仅聆听时上传麦克风音频。\n"
        "说“我在看电影”可开启防误唤，期间需间隔 0.5 至 6 秒连喊两声 Sophia。唤醒后说“恢复正常唤醒”即可关闭。\n"
        "回答时可直接插话，也可说“等一下”“暂停”或“停一下”后接着说。\n"
        "打断词后停顿时她会用当前音色回“你说”，提示响起后请听完再说。背景声音仍可能误打断。\n"
        f"固件预制反馈语音 {REPORT['embedded_ack']['clip_count']} 条。没有匹配音色时使用 80 毫秒短提示音。\n"
        "试说“Sophia，把灯改成蓝色”。网络不稳定时可能听到短提示音。\n"
        "普通回答后默认约 15 秒无交谈回待机，可选 10、15 或 30 秒。灯控整批成功且续答后约 8 秒。\n"
        "部分失败按普通回答计时，初始唤醒、打断和问句回答后约 30 秒，问句优先。\n"
        "说“晚安”或“我先去忙了”，她会根据语境回应并决定是否待机。设备不断电。普通超时安静待机。\n"
        "正常联网时待机灯默认为暗绿。手动选色或关灯保持到下次本地唤醒，故障、配网或断网可暂时覆盖。急停清除手动设置并熄灯。\n"
        "可用网页或语音调节音量和静音。语音只读写当前选中的个人档案，访客模式下语音不能读写私人记忆。\n"
        "每个个人档案最多保存 10 条记忆，每条最多 128 个 UTF-8 字节。\n"
        "保存记忆和音量需要可写的 DATA 分区。本包不含 DATA 镜像，设备不会自动格式化。\n"
        "支持 Momo、Tina 和 Cici，默认 Momo。默认断句模式为 semantic_vad，可改用 server_vad。\n"
        "上行固定 16 kHz，下行默认 24 kHz，以会话确认值为准。\n"
        "读取原普通配置时忽略原模型字段。升级前请备份，重新保存的配置可能无法由旧固件读取。\n"
        "Only qwen3.8-omni-flash-realtime is supported. Select Momo (default), Tina or Cici.\n"
        "Turn detection defaults to semantic_vad. You can select server_vad instead.\n"
        "Input is 16 kHz. Output defaults to 24 kHz and follows the confirmed session rate.\n"
        "Open #persona from setup. Voice, VAD, idle time and persona apply on the next wake. Voices share profiles.\n"
        "Enter a Beijing workspace ID, dedicated domain or WSS URL. Test the connection while online and idle.\n"
        "Restart for changes to Wi-Fi, voice service enablement, the endpoint or API key.\n"
        "Choose a profile under Customize. Saved profiles take effect on the next wake. The device stores them\n"
        "locally and sends the active profile to Bailian during chat. Guest omits personal details. There is no\n"
        "admin login. Use only on a trusted, isolated network and keep sensitive information out of profiles.\n"
        "Say Sophia and keep speaking. If you pause, Qwen responds naturally in the selected voice.\n"
        "When strict wake guard is on, say Sophia twice, 0.5 to 6 seconds apart.\n"
        "Speak during a reply, or say deng yi xia, zan ting or ting yi xia and continue speaking.\n"
        "If you pause after a stop phrase, she replies 你说. Wait until it finishes. Background sounds may interrupt.\n"
        "You may hear a short tone if the connection is unstable.\n"
        "Idle timeout is 15 seconds by default (10/15/30) after an ordinary answer or partial failure,\n"
        "8 after an all-success light batch and reply, and 30 after wake, interruption or a question. Questions take priority.\n"
        "Say 晚安 or 我先去忙了 and she can respond and decide whether to enter standby.\n"
        "The device stays powered on. When online and idle, the status light defaults to dim green.\n"
        "A manual color or lights-off setting lasts until the next local wake. Faults, setup and loss of\n"
        "connectivity can temporarily override it. Emergency stop clears the setting and turns the light off.\n"
        "Use the web page or voice to adjust volume and mute. Voice requests can access only the selected personal\n"
        "profile. In guest mode, voice requests cannot read or write private memories. Each personal profile\n"
        "holds up to 10 memories of at most 128 UTF-8 bytes each.\n"
        "Saving memories and volume requires writable DATA. This package omits the DATA image.\n"
        "The device never formats DATA automatically.\n"
        "Ordinary timeout enters standby quietly.\n"
        "If the selected voice has no matching interruption prompt, a short tone replaces 你说.\n"
        "The saved model field in older standard configurations is ignored. Back up before upgrading.\n"
        "Earlier firmware may not read newly saved settings. Enter a dedicated Beijing domain or full WSS URL.\n"
        "The device fills in the fixed model automatically. Replace any public address with a dedicated address.\n"
        "Re-enter your API key when changing hosts.\n",
        encoding="utf-8")
    shutil.copyfile(ESP_SR / "LICENSE", folder / "LICENSE-ESP-SR.txt")
    names += ["RELEASE.json", "README.txt", "LICENSE-ESP-SR.txt"]
    hashes = {name: artifact(folder / name)["sha256"] for name in names}
    (folder / "SHA256SUMS.txt").write_text("".join(f"{val}  {name}\n" for name, val in hashes.items()),
                                          encoding="ascii")
    hashes["SHA256SUMS.txt"] = artifact(folder / "SHA256SUMS.txt")["sha256"]
    archive = folder.parent / (stem + ".zip")
    with zipfile.ZipFile(archive, "x", zipfile.ZIP_DEFLATED) as packed:
        for name in hashes:
            packed.write(folder / name, name)
    with zipfile.ZipFile(archive) as packed:
        for name, digest in hashes.items():
            require(hashlib.sha256(packed.read(name)).hexdigest() == digest, f"ZIP mismatch: {name}")
    if MODE == "release":
        dest = ROOT / "Doc/04_releases" / VERSION
        dest.parent.mkdir(parents=True, exist_ok=True)
        require(not dest.exists(), "Release version already exists")
        folder.rename(dest)
        folder = dest
    REPORT["package"] = rel(folder)
    REPORT["artifacts"].extend([artifact(archive), artifact(folder / "SHA256SUMS.txt")])


def wave1_capture_tests():
    run("wave1_capture_tests", [PY, "-B", ROOT / "tests/s31_wave1/test_capture.py", "-v"])


def wave1_bench():
    """Build only the isolated instrumented image. Never flash or select an OTA slot."""
    idf_environment()
    wave1_capture_tests()
    project = ROOT / "tests/s31_wave1"
    build = CI / MODE
    prepare_output_dir(build)
    require((LUA / "lua.h").is_file() and (APP / "managed_components/espressif__esp_codec_dev").is_dir(),
            "Prepare the pinned dependencies with -Mode fast first")
    variant = MODE.removeprefix("wave1-")
    defaults = [project / "sdkconfig.defaults", project / (variant + ".defaults")]
    env = dict(os.environ, IDF_COMPONENT_MANAGER="0",
               SDKCONFIG_DEFAULTS=";".join(p.as_posix() for p in defaults))
    env.pop("PYTHONPATH", None)
    config = build / "sdkconfig"
    signature = hashlib.sha256(b"".join(p.read_bytes() for p in defaults)).hexdigest()
    stamp = build / "defaults.sha256"
    if not stamp.is_file() or stamp.read_text(encoding="ascii") != signature:
        config.unlink(missing_ok=True)
        stamp.unlink(missing_ok=True)
    cmd = [*IDF_CMD, "-B", build, "-D", "CCACHE_ENABLE=OFF", "-D", f"SDKCONFIG={config.as_posix()}",
           "-D", f"SDKCONFIG_DEFAULTS={env['SDKCONFIG_DEFAULTS']}"]
    run("wave1_build", [*cmd, "build"], project, env)
    with step("verify_wave1"):
        desc = read(build / "project_description.json")
        cfg = read(build / "config/sdkconfig.json")
        require(desc["target"] == TARGET and desc["git_revision"] == "v6.1.1", "Unexpected IDF or target")
        require(bool(cfg.get("SPI_FLASH_AUTO_SUSPEND")) == (variant == "suspend") and
                bool(cfg.get("SPIRAM_XIP_FROM_PSRAM")) == (variant == "xip"), "Wrong flash mode")
        if variant == "suspend":
            require(cfg["SPI_FLASH_SUSPEND_TSUS_VAL_US"] == cfg["SPI_FLASH_SUSPEND_TRS_VAL_US"] == 50,
                    "Unexpected suspend timing")
        else:
            require(cfg["SPIRAM_FETCH_INSTRUCTIONS"] and cfg["SPIRAM_RODATA"] and
                    cfg["SPIRAM_FLASH_LOAD_TO_PSRAM"], "Missing XIP relocation")
        require(cfg["I2S_ISR_IRAM_SAFE"] and cfg["WL_SECTOR_SIZE"] == 4096 and cfg["FATFS_SECTOR_4096"]
                and cfg["ESP_CONSOLE_SECONDARY_NONE"] and cfg["FREERTOS_HZ"] == 1000
                and cfg["ESPTOOLPY_FLASHSIZE"] == "16MB" and cfg["PARTITION_TABLE_OFFSET"] == 0x9000
                and not cfg.get("SPI_FLASH_FORCE_ENABLE_XMC_C_SUSPEND"), "Probe configuration drift")
        table = artifact(build / "partition_table/partition-table.bin")
        require(table["sha256"] == TABLE_SHA256, "Probe partition map changed")
        app = artifact(build / "s31_wave1.bin")
        require(app["size_bytes"] <= 5 * 1024 * 1024, "Probe does not fit inactive slot")
        REPORT["artifacts"].extend([app, table, artifact(build / "s31_wave1.elf")])
        REPORT["wave1"] = dict(variant=variant, target=TARGET, hardware_run=False, defaults_sha256=signature)
        require(all(not s.get("warnings") for s in REPORT["steps"]), "Probe build emitted warnings")
        stamp.write_text(signature, encoding="ascii")


def main():
    start = time.monotonic()
    CI.mkdir(exist_ok=True)
    output = CI / "last-report.json"
    save(output, REPORT)
    try:
        require(MODE in {"fast", "full", "release", "frontend", "compat", "wave1-suspend", "wave1-xip"},
                "Invalid mode")
        require(MODE == "release" or not VERSION, "-Version only applies to release")
        prepare_output_dir(LOGS)
        git_state()
        if MODE.startswith("wave1-"):
            wave1_bench()
            git_state("_end")
            REPORT["status"] = "PASS"
            return 0
        if MODE == "frontend":
            frontend()
            git_state("_end")
            REPORT["status"] = "PASS"
            return 0
        toolchain()
        if MODE != "fast":
            with step("verify_board_defaults"):
                verify_board_defaults(read(BUILD / "config/sdkconfig.json"))
        if not COMPAT:
            wave1_capture_tests()
            host()
        frontend()
        run("idf_build", [*IDF_BUILD, "build"], APP)
        with step("verify_firmware"):
            names = inspect_build()
        git_state("_end")
        if MODE in {"full", "release"}:
            with step("package"):
                package(names)
        REPORT["status"] = "PASS"
    except Exception as exc:
        REPORT["error"] = str(exc)
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    finally:
        REPORT["duration_sec"] = round(time.monotonic() - start, 3)
        tmp = output.with_suffix(".tmp")
        save(tmp, REPORT)
        tmp.replace(output)
        print(f"{REPORT['status']} {output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
