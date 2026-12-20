# SPDX-License-Identifier: Apache-2.0
"""Exercise the S31 control adapter, runtime, profile and pthread Lua workers."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
MAIN = APP / "main"
QR = APP / "components/qwen_realtime"
ENGINE = APP / "components/engine"
JSON = APP / "components/s31_json"
LUA = APP / "managed_components/espressif__lua/lua"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
LUA_UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
             "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()


def run(tmp, *, wave3=False):
    compiler = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not compiler:
        raise SystemExit("Set HOST_CC to the full path of a pthread-capable GCC")
    cc = Path(compiler).resolve()
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    common = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-DLUA_32BITS=1",
              "-DLUAI_MAXCCALLS=32", "-I", LUA]
    subprocess.run([sys.executable, "-B", QR / "lua/pack_skills.py", QR / "lua/skills",
                    tmp / "qr_skill_bundle.h"], check=True, cwd=tmp, env=env)
    subprocess.run([*common, "-Wno-unused-function", "-c",
                    *(LUA / f"{unit}.c" for unit in LUA_UNITS)], check=True, cwd=tmp, env=env)
    includes = [HERE, tmp, HERE.parent / "seed/mocks", ROOT / "tests/qwen_realtime/profile_mocks",
                ROOT / "tests/qwen_realtime/config_mocks", ROOT / "components/claw_modules/claw_core/include",
                MAIN, ENGINE, ENGINE / "include", APP / "components/data_store/include",
                QR / "lua", QR / "config", QR / "include", CJSON, JSON / "include"]
    sources = [HERE / "test_runtime.c", HERE / "mock_nvs.c", MAIN / "s31_runtime.c",
               MAIN / "realtime_control.c", MAIN / "realtime_control_platform.c",
               MAIN / "realtime_lua_commands.c", QR / "lua/qr_script_store.c",
               QR / "config/qr_profile.c", QR / "config/qr_profile_nvs.c",
               JSON / "s31_json.c", CJSON / "cJSON.c", *sorted(ENGINE.glob("*/*.c"))]
    exe = tmp / "test_runtime.exe"
    flags = [*common, "-Werror", "-pthread", "-DENGINE_HOST_TEST=1", "-DQR_SCRIPT_DATA_STORE=1",
             *(f"-I{p}" for p in includes)]
    if wave3:
        # Keep the existing wire and seed fixtures. Only the runtime under
        # test needs the Wave 3 boot hook, supplied by the test translation unit.
        runtime = MAIN / "s31_runtime.c"
        flags.extend(["-I", APP / "components/skill_registry/include"])
        obj = tmp / "runtime_wave3.o"
        subprocess.run([*flags, "-DS31_WAVE3=1", "-c", runtime, "-o", obj],
                       check=True, cwd=tmp, env=env)
        sources[sources.index(runtime)] = obj
        flags.extend(["-DTEST_WAVE3_RUNTIME=1", "-I", ROOT / "tests/s31_wave3/runtime"])
    subprocess.run([*flags, *sources, *(tmp / f"{unit}.o" for unit in LUA_UNITS),
                    "-lm", "-o", exe], check=True, cwd=tmp, env=env)
    checks = 0
    # Process isolation also resets the real engine's once-only boot guard.
    for case in ("offline", "mounted"):
        result = subprocess.run([exe, case], check=True, cwd=tmp, env=env,
                                stdout=subprocess.PIPE, timeout=30)
        checks += int(result.stdout)
    label = "wave3_runtime" if wave3 else "runtime"
    print(f"{label}: {checks}/{checks} checks PASS")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s31-runtime-") as directory:
        run(Path(directory))
