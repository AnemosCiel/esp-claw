# SPDX-License-Identifier: Apache-2.0
"""Exercise the production LED owner and engine safety with simulated RMT."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
QR = APP / "components/qwen_realtime"
ENGINE = APP / "components/engine"
LUA = APP / "managed_components/espressif__lua/lua"


def main():
    cc = shutil.which(os.getenv("HOST_CC", "gcc")) or shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a C11 compiler with pthread support")
    os.environ["PATH"] = str(Path(cc).parent) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="s31-light4-") as temp:
        out = Path(temp)
        exe = out / "light4.exe"
        # Both legacy gates must still provide the original synchronous driver.
        for flags in ([], ["-DS31_WAVE4=0"]):
            subprocess.run([
                cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-O2", *flags,
                "-I", QR, HERE.parents[1] / "qwen_realtime/test_light.c", QR / "qr_indicator.c",
                "-o", exe,
            ], cwd=out, check=True)
            subprocess.run([exe], cwd=out, check=True, timeout=5, stdout=subprocess.DEVNULL)
        subprocess.run([
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread", "-O2",
            "-DS31_WAVE4=1", "-DLUA_32BITS=1", "-I", QR, "-I", QR / "include", "-I", ENGINE,
            "-I", ENGINE / "include", "-I", LUA, "-I", APP / "components/board_profile/include",
            HERE / "test_light.c", ENGINE / "safety/engine_safety.c", ENGINE / "oneshot/engine_voice.c",
            "-o", exe,
        ], cwd=out, check=True)
        subprocess.run([exe], cwd=out, check=True, timeout=25)


if __name__ == "__main__":
    main()
