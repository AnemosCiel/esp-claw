# SPDX-License-Identifier: Apache-2.0
"""Real Lua, voice jobs and safety epochs. No shared build or CI directory."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
ENGINE = APP / "components/engine"
QR = APP / "components/qwen_realtime/lua"
LUA = APP / "managed_components/espressif__lua/lua"
UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
         "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()


def main():
    cc = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a C11 compiler")
    cc = Path(cc).resolve()
    os.environ["PATH"] = str(cc.parent) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="s31-lua3-") as tmp:
        out = Path(tmp)
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-DLUA_32BITS=1",
                 "-DLUAI_MAXSTACK=1000000", "-DLUAI_MAXCCALLS=32", "-I", LUA]
        subprocess.run([*flags, "-Wno-unused-function", "-c",
                        *(LUA / f"{unit}.c" for unit in UNITS)], cwd=out, check=True)
        common = [*flags, "-Werror", "-pedantic", "-I", QR, "-I", ENGINE / "include",
                  QR / "qr_lua.c", *(out / f"{unit}.o" for unit in UNITS)]
        # Neither legacy configuration may need registry headers or symbols.
        for mode, defines in (("undefined", []), ("zero", ["-DS31_WAVE3=0"])):
            legacy = out / f"legacy-{mode}.exe"
            subprocess.run([*common, *defines, HERE / "legacy.c", "-lm", "-o", legacy],
                           cwd=out, check=True)
            subprocess.run([legacy], cwd=out, check=True, timeout=10)
        exe = out / "lua3.exe"
        subprocess.run([*common, "-DENGINE_HOST_TEST=1", "-DS31_WAVE3=1", "-I", ENGINE,
                        "-I", APP / "components/skill_registry/include",
                        ENGINE / "oneshot/engine_voice.c", ENGINE / "safety/engine_safety.c",
                        HERE / "test_lua.c", "-lm", "-o", exe], cwd=out, check=True)
        subprocess.run([exe], cwd=out, check=True, timeout=15)


if __name__ == "__main__":
    main()
