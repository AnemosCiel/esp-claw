# SPDX-License-Identifier: Apache-2.0
"""Exercise the real boot handlers, service and Lua VM without sockets or shared outputs."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
QR = APP / "components/qwen_realtime"
LUA = APP / "managed_components/espressif__lua/lua"
MOCKS = HERE.parents[1] / "qwen_realtime/service_mocks"
UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
         "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()


def main():
    cc = shutil.which(os.environ.get("HOST_CC", "gcc"))
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a C11 compiler")
    env = dict(os.environ, PATH=str(Path(cc).resolve().parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="s31-time4-") as tmp:
        out = Path(tmp)

        def run(*args, capture=False):
            return subprocess.run(args, cwd=out, env=env, check=True, timeout=90,
                                  stdout=subprocess.PIPE if capture else None, text=True).stdout

        # Isolate same-directory platform headers without editing the boot code.
        shutil.copyfile(APP / "main/realtime_main.c", out / "realtime_main.c")
        (out / "freertos").mkdir()
        for name in ("app_config captive_dns esp_board_manager_includes esp_check esp_event "
                     "esp_netif_sntp esp_system freertos/task freertos/idf_additions http_server "
                     "nvs_flash realtime_control_platform realtime_lua_cli s31_runtime wifi_manager").split():
            (out / f"{name}.h").touch()
        (out / "engine.h").write_text("#include <stdint.h>\nuint32_t engine_epoch(void);\n")
        (out / "data_store.h").write_text("#include <stdbool.h>\nbool data_store_ready(void);\n")
        flags = [cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-DLUA_32BITS=1",
                 "-DLUAI_MAXSTACK=1000000", "-DLUAI_MAXCCALLS=32", "-I", LUA]
        run(*flags, "-Wno-unused-function", "-c", *(LUA / f"{u}.c" for u in UNITS))
        total = 0
        for mode in (None, 0, 1):
            opts = [] if mode is None else [f"-DS31_WAVE4={mode}"]
            common = [*flags, "-Werror", *opts, "-I", QR / "lua", "-I", APP / "components/engine/include"]
            run(*common, "-c", HERE / "clock.c")
            exe = out / "time.exe"
            run(*flags, *opts, "-Werror", "-Wno-unused-parameter", "-DESP_PLATFORM",
                *(f"-I{p}" for p in (out, MOCKS, QR / "include", QR / "audio", QR / "net",
                                      QR / "config", QR / "lua")),
                HERE / "test_time.c", QR / "qwen_realtime.c", out / "clock.o",
                *(out / f"{u}.o" for u in UNITS), "-lm", "-o", exe)
            for case in (["normal", "ap", "readonly", "fallback", "audio_fail", "tz_fail"]
                         if mode == 1 else ["legacy"]):
                total += int(run(exe, case, capture=True))
        print(f"time4: {total}/{total} checks PASS")


if __name__ == "__main__":
    main()
