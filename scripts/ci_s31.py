"""ESP32-S31 build and packaging. Entry point: scripts/ci.ps1."""
from contextlib import contextmanager
from datetime import datetime
from pathlib import Path
import gzip
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
CI = ROOT / ".ci"
APP = ROOT / "application/edge_agent"
BUILD = APP / "build"
COMPONENTS = APP / "components"
FRONTEND = COMPONENTS / "http_server/frontend_source"
QR = COMPONENTS / "qwen_realtime"
TEST = ROOT / "tests/qwen_realtime"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
ESP_SR = APP / "managed_components/espressif__esp-sr"
BOARD = "esp32_s31_coreboard1"
TARGET = "esp32s31"
IDF = Path(os.getenv("IDF_PATH") or Path(os.getenv("LOCALAPPDATA", "")) / "EdgeCraft/idf611")
TOOLS = Path(os.getenv("IDF_TOOLS_PATH") or "C:/Espressif/tools")
PY = Path(sys.executable)
IDF_CMD = [PY, IDF / "tools/idf.py"]
MODE = sys.argv[1]
VERSION = sys.argv[2] if len(sys.argv) > 2 else ""
REPORT = dict(schema="local-ci-report/v1", project="esp-claw", mode=MODE,
              timestamp=datetime.now().astimezone().isoformat(timespec="seconds"),
              git_head=None, git_branch=None, git_dirty=None, steps=[], artifacts=[], status="FAIL")


def require(ok, msg):
    if not ok:
        raise RuntimeError(msg)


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


def run(name, cmd, cwd=ROOT, env=None):
    cmd = list(map(str, cmd))
    with step(name, subprocess.list2cmdline(cmd)) as entry:
        log = CI / (name + ".log")
        entry.update(log=rel(log), cwd=rel(cwd))
        with log.open("w", encoding="utf-8") as stream, subprocess.Popen(
                cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace") as process:
            for line in process.stdout:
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


def toolchain():
    local = CI / "bmgr"
    paths = [PY.parent, IDF / "tools", TOOLS / "riscv32-esp-elf/esp-15.2.0_20251204/riscv32-esp-elf/bin",
             TOOLS / "cmake/4.0.3/bin", TOOLS / "ninja/1.12.1", TOOLS / "esp32ulp-elf/2.38_20240113/esp32ulp-elf/bin"]
    os.environ.update(IDF_PATH=IDF.as_posix(), IDF_TARGET=TARGET, IDF_TOOLS_PATH=TOOLS.as_posix(),
                      IDF_PYTHON_ENV_PATH=str(PY.parent.parent), IDF_VERSION="6.1.1", ESP_IDF_VERSION="6.1.1",
                      IDF_CCACHE_ENABLE="0", ESP_ROM_ELF_DIR=(TOOLS / "esp-rom-elfs/20241011").as_posix(),
                      PYTHONUTF8="1", PYTHONDONTWRITEBYTECODE="1", CI="true", COREPACK_ENABLE_DOWNLOAD_PROMPT="0",
                      PATH=os.pathsep.join(map(str, paths)) + os.pathsep + os.environ["PATH"])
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
        run("board", [*IDF_CMD, "bmgr", "-c", "./boards", "-b", BOARD], APP)
    if (refresh or not (APP / "sdkconfig").exists() or not (BUILD / "config/sdkconfig.json").exists()
            or not (CJSON / "cJSON.c").exists() or not (BUILD / "CMakeCache.txt").exists()
            or not (BUILD / "esp-idf/qwen_realtime/qr_mn7.z").exists()):
        run("reconfigure", [*IDF_CMD, "-D", "CCACHE_ENABLE=OFF", "reconfigure"], APP)


def host_tally(name, result):
    # A soak line reports balanced cJSON allocations, not test assertions.
    formats = {
        "audio": r"audio: {} PASS",
        "config": r"Qwen config: {} checks PASS",
        "config_api": r"Qwen HTTP/NVS: {} checks PASS, [0-9]+ commits",
        "service": r"service: {} checks PASS",
        "net": r"net: {} checks PASS",
        "light": r"light: {} checks PASS",
    }
    pattern = re.compile(formats[name].format(r"([1-9][0-9]*)/([1-9][0-9]*)"))
    require(not re.search(r"\bFAIL(?:ED|URE)?\b", result, re.I), f"Failure in {name} log")
    prefix = formats[name].split(":", 1)[0] + ":"
    lines = [line for line in result.splitlines() if line.startswith(prefix)]
    match = pattern.fullmatch(lines[0]) if len(lines) == 1 else None
    require(match and match[1] == match[2],
            f"Missing, ambiguous or incomplete PASS tally: {name}")
    return int(match[1])


def host():
    cc = Path(os.getenv("HOST_CC") or "D:/msys64/ucrt64/bin/gcc.exe")
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    common = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
    config = QR / "config"
    suites = {
        "audio": ["-pedantic", "-I", QR / "audio", QR / "audio/qr_audio_dsp.c"],
        "light": ["-pedantic", "-I", QR],
        "config": ["-pedantic", "-I", config, config / "qr_config.c"],
        "service": ["-pedantic", "-DESP_PLATFORM", "-I", TEST / "service_mocks", "-I", QR / "include",
                    "-I", QR / "audio", "-I", QR / "net", "-I", config,
                    QR / "qwen_realtime.c", config / "qr_config.c"],
        "net": ["-pedantic", "-I", QR / "net", "-I", CJSON, QR / "net/qr_protocol.c", CJSON / "cJSON.c"],
        "config_api": ["-DESP_PLATFORM", "-I", TEST / "config_mocks", "-I", QR / "include", "-I", config, "-I", CJSON,
                       config / "qr_config.c", config / "qr_config_nvs.c", CJSON / "cJSON.c",
                       COMPONENTS / "http_server/http_server_qwen_api.c"],
    }
    counts = REPORT["host_tests"] = {}
    for name, args in suites.items():
        exe = CI / f"test_{name}.exe"
        run(f"compile_{name}", [*common, TEST / f"test_{name}.c", *args, "-o", exe], env=env)
        result = run(f"test_{name}", [exe], env=env)
        counts[name] = host_tally(name, result)
    REPORT["host_checks_passed"] = sum(counts.values())


def frontend():
    dist = FRONTEND / "dist/index.html.gz"
    before = artifact(dist)
    if MODE != "fast":
        pnpm = ["corepack.cmd", "pnpm@10.34.10"]
        run("frontend_install", [*pnpm, "install", "--frozen-lockfile"], FRONTEND)
        run("frontend_typecheck", [*pnpm, "typecheck"], FRONTEND)
        run("frontend_build", [*pnpm, "build"], FRONTEND)
        result = run("frontend_test", [*pnpm, "run", "test:qwen"], FRONTEND)
        found = re.search(r"Qwen UI: (\d+)/(\d+) checks PASS", result)
        require(found and int(found[1]) > 0 and found[1] == found[2], "Missing UI test tally")
        REPORT["frontend_checks_passed"] = int(found[1])
    with step("frontend_verify"):
        html = gzip.decompress(dist.read_bytes())
        require(b"qwen" in html.lower(), "Missing Qwen UI")
        if MODE != "fast":
            require(html == (FRONTEND / "dist/index.html").read_bytes(), "Frontend gzip mismatch")
            require(before == artifact(dist), "Rebuilt dist differs from source tree, review before retry")
        REPORT["artifacts"].append(before)
        REPORT["frontend_gzip"] = before


def verify_board_defaults(config):
    required = ("CODEC_ES8311_SUPPORT", "QWEN_REALTIME", "ESP_HTTPS_SERVER_ENABLE",
                "MBEDTLS_X509_CRT_WRITE_C", "ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG",
                "SPIRAM_MODE_OCT", "ESP_WS_CLIENT_SEPARATE_TX_LOCK")
    missing = ["CONFIG_" + key for key in required if config.get(key) is not True]
    network = {
        "ESP_WIFI_STATIC_RX_BUFFER_NUM": 6,
        "ESP_WIFI_DYNAMIC_RX_BUFFER_NUM": 16,
        "ESP_WIFI_RX_BA_WIN": 12,
        "LWIP_TCP_WND_DEFAULT": 17280,
        "LWIP_TCP_SND_BUF_DEFAULT": 11520,
        "LWIP_TCP_RECVMBOX_SIZE": 14,
    }
    missing.extend(f"CONFIG_{key}={value} (got {config.get(key)})"
                   for key, value in network.items() if config.get(key) != value)
    if config.get("ESP_BOARD_NAME") != BOARD:
        missing.append("CONFIG_ESP_BOARD_NAME=" + BOARD)
    REPORT["verified_sdkconfig"] = {key: config.get(key) for key in (*required, *network)}
    require(not missing, "Missing S31 defaults: " + ", ".join(missing) +
            ". Back up and move aside application/edge_agent/sdkconfig and its build directory, "
            "then rerun scripts/ci.ps1 -Mode full for a clean build.")


def verify_embedded_frontend(app_path):
    bundle = (FRONTEND / "dist/index.html.gz").read_bytes()
    digest = hashlib.sha256(bundle).hexdigest()
    require(bundle and digest == REPORT["frontend_gzip"]["sha256"], "UI changed during firmware build")
    offset = app_path.read_bytes().find(bundle)
    require(offset >= 0, "Firmware does not contain the verified index.html.gz. "
            "Clean the IDF build directory and rerun scripts/ci.ps1 -Mode full.")
    REPORT["embedded_frontend"] = dict(offset_bytes=offset, size_bytes=len(bundle), sha256=digest)


def voice_profiles(header):
    # Read the generated decimal literals directly. No recordings or DSP tools
    # are needed on a build host to reproduce the little-endian S31 float data.
    entries = re.findall(r'\.voice\s*=\s*"([^"]+)"\s*,\s*\.sos\s*=\s*\{(.*?)\}\s*\}',
                         header, flags=re.S)
    require(sorted(name for name, _ in entries) == ["Serena", "xuxiaoqiao_v3.1"],
            "Expected exactly two Daniya EQ profiles")
    for name, body in entries:
        rows = re.findall(r"\{([^{}]+)\}", body)
        require(len(rows) == 5, f"Expected five EQ stages for {name}")
        values = []
        for row in rows:
            fields = [v.strip() for v in row.split(",")]
            require(len(fields) == 5 and all(re.fullmatch(r"-?\d+\.\d+e[+-]\d+f", v) for v in fields),
                    f"Invalid EQ coefficients for {name}")
            values.extend(float(v[:-1]) for v in fields)
        yield name, struct.pack("<25f", *values)


def verify_embedded_eq(app_path):
    image = app_path.read_bytes()
    # Map the linked voice pointers through the ESP image segment headers.
    # Finding the strings alone could also match an unrelated config default.
    require(len(image) >= 24 and image[0] == 0xe9, "Invalid ESP image header")
    segments = []
    pos = 24
    for _ in range(image[1]):
        require(pos + 8 <= len(image), "Truncated ESP segment header")
        address, size = struct.unpack_from("<II", image, pos)
        pos += 8
        require(pos + size <= len(image), "Truncated ESP segment")
        segments.append((address, pos, size))
        pos += size
    header = (QR / "audio/qr_daniya_profile.h").read_text(encoding="utf-8")
    matched = {}
    for name, data in voice_profiles(header):
        offset = image.find(data)
        require(any(start + 4 <= offset and offset + len(data) <= start + size
                    for _, start, size in segments), f"Missing embedded EQ for {name}")
        pointer, = struct.unpack_from("<I", image, offset - 4)
        label = name.encode("ascii") + b"\0"
        require(any(address <= pointer and pointer + len(label) <= address + size and
                    image.startswith(label, start + pointer - address) for address, start, size in segments),
                f"Incorrect embedded EQ voice binding for {name}")
        matched[name] = dict(offset_bytes=offset, size_bytes=len(data), float_count=25,
                             sha256=hashlib.sha256(data).hexdigest())
    REPORT["embedded_voice_eq"] = matched


def verify_embedded_wake(app_path):
    bundle = (BUILD / "esp-idf/qwen_realtime/qr_mn7.z").read_bytes()
    app = app_path.read_bytes()
    offset = app.find(bundle)
    require(offset >= 0 and len(bundle) > 8, "Missing embedded MultiNet7 image")
    digest = hashlib.sha256(bundle).hexdigest()
    require(hashlib.sha256(app[offset:offset + len(bundle)]).hexdigest() == digest, "Wake image hash mismatch")
    size, packed = struct.unpack_from("<II", bundle)
    require(0 < size <= 3 * 1024 * 1024 and 0 < packed < len(bundle) - 8, "Invalid wake image size")
    require(bundle[8 + packed:] == (ESP_SR / "LICENSE").read_bytes(), "Missing ESP-SR license")
    stream = zlib.decompressobj()
    raw = stream.decompress(bundle[8:8 + packed], size + 1)
    require(stream.eof and not stream.unused_data and len(raw) == size, "Wake model length mismatch")
    source = ESP_SR / "model/multinet_model"
    expected = {f"mn7_cn/{p.name}": p.read_bytes() for p in (source / "mn7_cn").iterdir() if p.is_file()}
    expected["fst/commands_cn.txt"] = b"1,da ni ya\n\0"
    require(struct.unpack_from("<I", raw)[0] == 2, "Unexpected wake model count")
    pos, ranges, hashes = 4, [], {}
    for _ in range(2):
        model, count = struct.unpack_from("<32sI", raw, pos)
        pos += 36
        name = model.rstrip(b"\0").decode("ascii")
        require(name in ("mn7_cn", "fst") and 0 < count <= len(expected), "Invalid model directory")
        for _ in range(count):
            filename, start, length = struct.unpack_from("<32sII", raw, pos)
            pos += 40
            key = name + "/" + filename.rstrip(b"\0").decode("ascii")
            require(key in expected and start + length <= size, f"Unknown or truncated wake asset: {key}")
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
                                   commands=[dict(id=1, phrase="da ni ya")],
                                   uncompressed_sha256=hashlib.sha256(raw).hexdigest(), files=hashes)


def inspect_build():
    project = read(BUILD / "project_description.json")
    config = read(BUILD / "config/sdkconfig.json")
    require(project["target"] == TARGET and project["git_revision"] == "v6.1.1", "Wrong target or IDF")
    verify_board_defaults(config)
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
    lines = (BUILD / "flash_args").read_text(encoding="utf-8").splitlines()
    require(sorted(lines[0].split()) == sorted(args["write_flash_args"]), "Flash settings differ")
    require([line.split() for line in lines[1:] if line.strip()] == list(map(list, files.items())),
            "Flash image list differs")
    for path in files.values():
        require(re.fullmatch(r"[\w./-]+\.bin", path) and ".." not in Path(path).parts
                and not Path(path).is_absolute() and (BUILD / path).resolve().is_relative_to(BUILD.resolve()),
                f"Invalid image path: {path}")
    for key in ("bootloader", "partition-table", "app"):
        require(files[args[key]["offset"]] == args[key]["file"], f"Missing {key}")
    table = (BUILD / args["partition-table"]["file"]).read_bytes()
    parts = REPORT["partitions"] = []
    for pos in range(0, len(table), 32):
        magic, kind, subtype, offset, size, label, _ = struct.unpack_from("<HBBII16sI", table, pos)
        if magic in (0xebeb, 0xffff):
            break
        require(magic == 0x50aa and size, "Invalid ESP partition")
        parts.append(dict(label=label.rstrip(b"\0").decode(), offset=offset, size_bytes=size,
                          type=kind, subtype=subtype))
    app = next(p for p in parts if p["type"] == 0 and p["offset"] == int(args["app"]["offset"], 0))
    app_path = BUILD / args["app"]["file"]
    binary = artifact(app_path)
    with step("verify_embedded_wake"):
        verify_embedded_wake(app_path)
    with step("verify_embedded_voice_eq"):
        verify_embedded_eq(app_path)
    if MODE != "fast":
        verify_embedded_frontend(app_path)
    REPORT["app"] = dict(**binary, partition=app["label"], partition_bytes=app["size_bytes"],
                         free_bytes=app["size_bytes"] - binary["size_bytes"])
    require(REPORT["app"]["free_bytes"] >= 0, "App partition overflow")
    flash_bytes = int(args["flash_settings"]["flash_size"].removesuffix("MB")) * 1024 * 1024
    images = REPORT["flash_images"] = []
    previous_end = 0
    for base, path in sorted(files.items(), key=lambda pair: int(pair[0], 0)):
        start = int(base, 0)
        item = artifact(BUILD / path)
        end = start + item["size_bytes"]
        require(previous_end <= start and end <= flash_bytes, f"Image out of range: {path}")
        previous_end = end
        if path not in (args["bootloader"]["file"], args["partition-table"]["file"]):
            require(any(p["offset"] == start and p["size_bytes"] >= item["size_bytes"] for p in parts),
                    f"Partition missing or too small: {path}")
        REPORT["artifacts"].append(item)
        images.append(dict(offset=base, path=path, sha256=item["sha256"], size_bytes=item["size_bytes"]))
    return [*files.values(), "flash_args", "flasher_args.json"]


def package(names):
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
                                      "git_dirty", "timestamp", "flash_images", "embedded_wake",
                                      "embedded_voice_eq")}
    save(folder / "RELEASE.json", dict(manifest, version=VERSION or None))
    (folder / "README.txt").write_text(
        "ESP32-S31-Function-CoreBoard-1 (ES8311), ESP-IDF v6.1.1\n"
        "First install only. This overwrites application and filesystem data. Back up first.\n"
        "Extract all files. From this directory in the IDF shell, replace COMx with your port:\n"
        'python -m esptool --chip esp32s31 --port COMx --no-stub write-flash "@flash_args"\n'
        "Connect to the device hotspot (default esp-claw-XXXXXX) and open https://192.168.4.1/#qwen\n"
        "Compare the browser certificate SHA-256 fingerprint with the serial console (115200 baud).\n"
        "Only if they match, enter your Wi-Fi settings and Beijing Bailian API key.\n"
        "保存并启用语音后设备自动重启。待机时在本地识别“达妮娅”，不上传麦克风音频。\n"
        "喊“达妮娅”，听到提示音后再说话。对话连接就绪后会持续上传麦克风音频，可连续聊天。\n"
        "试说“把灯改成蓝色”。说“就聊到这吧”“关机”或停止交谈 30 秒会断开并回到本地待机。\n"
        "内置达妮娅调音只对百炼女声 Serena 和徐小俏应用板端均衡。安装包不包含参考录音。\n"
        "上行固定 16 kHz。Qwen 3.5 Omni 请求 16 kHz 下行，Qwen Audio 3.1 默认按 24 kHz 接收，下行按会话确认值处理。\n"
        "保留配置升级时，仅 V1 的北京通用地址、3.5 Omni Flash、server_vad、Tina 整套旧默认在读取时于内存中改用 Serena。\n"
        "V2 显式选择不变。重新保存会写入 V2，旧固件无法直接读取，请在升级前备份。\n"
        "可选 Qwen Audio 本人声纹模式需要填写官方服务可访问的 HTTPS 本人录音链接。\n"
        "云端会读取该录音，唤醒后周围声音仍会上传供云端筛选。声纹模式失败时不会自动降级为普通对话。\n"
        "The default Qwen 3.5 Omni Flash Realtime needs no workspace ID. Advanced Qwen 3.8 setup\n"
        "requires a workspace-specific WSS endpoint and a matching API key.\n",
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


def main():
    start = time.monotonic()
    CI.mkdir(exist_ok=True)
    output = CI / "last-report.json"
    save(output, REPORT)
    try:
        require(MODE in {"fast", "full", "release"}, "Invalid mode")
        require(MODE == "release" or not VERSION, "-Version only applies to release")
        git_state()
        toolchain()
        if MODE != "fast":
            with step("verify_board_defaults"):
                verify_board_defaults(read(BUILD / "config/sdkconfig.json"))
        host()
        frontend()
        run("idf_build", [*IDF_CMD, "-D", "CCACHE_ENABLE=OFF", "build"], APP)
        with step("verify_firmware"):
            names = inspect_build()
        git_state("_end")
        if MODE != "fast":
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
