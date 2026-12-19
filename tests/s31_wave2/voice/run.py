# SPDX-License-Identifier: Apache-2.0
"""Exercise the S31 voice path with the engine workers and the real Lua bundle."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
QR = APP / "components/qwen_realtime"
NET = QR / "net"
ENGINE = APP / "components/engine"
JSON = APP / "components/s31_json"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
LUA = APP / "managed_components/espressif__lua/lua"
UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
         "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()


def main():
    cc = shutil.which(os.environ.get("HOST_CC", "gcc"))
    if not cc:
        raise SystemExit("Set HOST_CC to a C11 compiler with pthread support")
    os.environ["PATH"] = str(Path(cc).parent) + os.pathsep + os.environ["PATH"]
    base = ROOT / ".ci/a2-voice"
    base.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=base) as temp:
        out = Path(temp)
        subprocess.run([sys.executable, "-B", QR / "lua/pack_skills.py", QR / "lua/skills",
                        out / "qr_skill_bundle.h"], check=True, cwd=out)
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-DLUA_32BITS=1",
                 "-DLUAI_MAXSTACK=1000000", "-DLUAI_MAXCCALLS=32", "-I", LUA]
        subprocess.run([*flags, "-Wno-unused-function", "-c",
                        *(LUA / f"{unit}.c" for unit in UNITS)], cwd=out, check=True)
        exe = out / "test_voice.exe"
        subprocess.run([
            *flags, "-Werror", "-pedantic", "-pthread", "-DENGINE_HOST_TEST=1", "-DQR_SCRIPT_SKILLS=1",
            "-I", QR, "-I", NET, "-I", QR / "lua", "-I", QR / "config", "-I", out,
            "-I", ENGINE, "-I", ENGINE / "include", "-I", JSON / "include", "-I", CJSON,
            HERE / "test_voice.c", NET / "qr_protocol.c", NET / "qr_update.c",
            QR / "config/qr_profile.c", QR / "lua/qr_skills.c", QR / "lua/qr_lua.c",
            ENGINE / "oneshot/engine_voice.c", ENGINE / "safety/engine_safety.c",
            ENGINE / "safety/engine_workers.c", JSON / "s31_json.c", CJSON / "cJSON.c",
            *(out / f"{unit}.o" for unit in UNITS), "-lm", "-o", exe,
        ], cwd=out, check=True)
        subprocess.run([exe], cwd=out, check=True, timeout=30)


if __name__ == "__main__":
    main()
