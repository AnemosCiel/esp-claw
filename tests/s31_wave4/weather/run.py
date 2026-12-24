# SPDX-License-Identifier: Apache-2.0
"""Offline HTTP, cancellation, time and strict weather response checks."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
COMP = APP / "components"
QR = COMP / "qwen_realtime"
CJSON = APP / "managed_components/espressif__cjson/cJSON"


def main():
    compiler = os.environ.get("HOST_CC") or ("D:/msys64/ucrt64/bin/gcc.exe" if os.name == "nt" else "cc")
    cc = Path(shutil.which(compiler) or compiler).resolve(strict=True)
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="weather4-") as tmp:
        env.update(TMP=tmp, TEMP=tmp, TMPDIR=tmp)
        exe = Path(tmp) / "weather4.exe"
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                 "-I", HERE, "-I", QR / "config", "-I", QR / "lua",
                 "-I", COMP / "s31_json/include", "-I", CJSON]
        for options in ([], ["-DS31_WAVE4=0"]):
            subprocess.run([*flags, *options, "-c", QR / "lua/qr_weather.c", "-o", Path(tmp) / "legacy.o"],
                           check=True, cwd=tmp, env=env, timeout=60)
        subprocess.run([*flags, "-DS31_WAVE4=1", "-DQR_WEATHER_HOST=1",
                        HERE / "test_weather.c", QR / "lua/qr_weather.c", QR / "config/qr_config.c",
                        COMP / "s31_json/s31_json.c", CJSON / "cJSON.c", "-lm", "-o", exe],
                       check=True, cwd=tmp, env=env, timeout=90)
        subprocess.run([exe], check=True, cwd=tmp, env=env, timeout=15)


if __name__ == "__main__":
    main()
