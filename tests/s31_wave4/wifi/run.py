# SPDX-License-Identifier: Apache-2.0
"""Run the S31 Wi-Fi lease policy with a mock driver and real mutex."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
NET = HERE.parents[2] / "application/edge_agent/components/qwen_realtime/net"


def main():
    cc = shutil.which(os.getenv("HOST_CC", "gcc")) or shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a C11 compiler with pthread support")
    os.environ["PATH"] = str(Path(cc).parent) + os.pathsep + os.environ["PATH"]
    with tempfile.TemporaryDirectory(prefix="s31-wifi4-") as temp:
        exe = Path(temp) / "wifi4.exe"
        subprocess.run([
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread", "-O2",
            "-DS31_WAVE4=1", "-I", NET, HERE / "test_wifi.c", "-o", exe,
        ], cwd=temp, check=True)
        subprocess.run([exe], cwd=temp, check=True, timeout=10)


if __name__ == "__main__":
    main()
