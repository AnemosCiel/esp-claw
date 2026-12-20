# SPDX-License-Identifier: Apache-2.0
"""Registry + production manifest/JSON, with fault-injecting engine and DATA."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application" / "edge_agent"
COMP = APP / "components"
REG = COMP / "skill_registry"
QR = COMP / "qwen_realtime/lua"
LUA = APP / "managed_components/espressif__lua/lua"
UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
         "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()


def main():
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a native C11 compiler")
    compiler = shutil.which(cc)
    if compiler:
        os.environ["PATH"] = str(Path(compiler).parent) + os.pathsep + os.environ["PATH"]
    candidates = [APP / "managed_components" / "espressif__cjson" / "cJSON"]
    if os.environ.get("IDF_PATH"):
        candidates.append(Path(os.environ["IDF_PATH"]) / "components" / "json" / "cJSON")
    cjson = next((p for p in candidates if (p / "cJSON.c").is_file()), None)
    if not cjson:
        raise SystemExit("Resolve espressif/cjson or set IDF_PATH with components/json/cJSON")
    with tempfile.TemporaryDirectory(prefix="s31-registry-") as temp:
        exe = Path(temp) / "test_registry.exe"
        flags = [cc, "-std=c11", "-Wall", "-Wextra", "-O1", "-DLUA_32BITS=1",
                 "-DLUAI_MAXCCALLS=32", "-I", LUA]
        subprocess.run([*flags, "-Wno-unused-function", "-c",
                        *(LUA / f"{unit}.c" for unit in UNITS)], cwd=temp, check=True)
        subprocess.run([
            *flags, "-Werror", "-pedantic", "-pthread", "-DS31_WAVE3=1", "-I", QR,
            "-I", REG / "include", "-I", COMP / "engine/include", "-I", COMP / "data_store/include",
            "-I", COMP / "s31_json/include",
            "-I", cjson, HERE / "test_registry.c", REG / "skill_registry.c", REG / "manifest.c",
            COMP / "s31_json/s31_json.c", cjson / "cJSON.c", QR / "qr_lua.c",
            *(Path(temp) / f"{unit}.o" for unit in UNITS), "-lm", "-o", exe,
        ], cwd=temp, check=True)
        total = 0
        for mode in ("fallback", "recovery", "mounted", "capacity"):
            result = subprocess.run([exe, mode], check=True, timeout=30, stdout=subprocess.PIPE,
                                    text=True)
            if not re.fullmatch(r"[1-9][0-9]*\n", result.stdout):
                raise SystemExit(f"unexpected registry result for {mode}")
            total += int(result.stdout)
        print(f"registry: {total}/{total} checks PASS")


if __name__ == "__main__":
    main()
