# SPDX-License-Identifier: Apache-2.0
"""Build isolated HTTP handlers with the managed parser and host transport."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
COMP = APP / "components"
QR = COMP / "qwen_realtime"
JSON = APP / "managed_components/espressif__cjson/cJSON"


def main():
    compiler = os.environ.get("HOST_CC") or ("D:/msys64/ucrt64/bin/gcc.exe" if os.name == "nt" else "cc")
    cc = Path(shutil.which(compiler) or compiler).resolve(strict=True)
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="http4-") as tmp:
        exe = Path(tmp) / "http4.exe"
        args = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                "-DESP_PLATFORM", "-DCONFIG_QWEN_REALTIME_ONLY=1", "-DCONFIG_QWEN_REALTIME=1",
                "-I", ROOT / "tests/qwen_realtime/config_mocks",
                "-I", COMP / "app_config/include", "-I", QR / "include", "-I", QR / "config",
                "-I", COMP / "http_server", "-I", COMP / "s31_json/include", "-I", JSON]
        for option in ([], ["-DS31_WAVE4=0"]):
            subprocess.run([*args, *option, "-c", COMP / "http_server/http_server_qwen_api.c",
                            "-o", Path(tmp) / "legacy.o"], check=True, cwd=tmp, env=env)
        subprocess.run([*args, "-DS31_WAVE4=1",
                HERE / "test_http.c", QR / "config/qr_profile.c", QR / "config/qr_config.c",
                QR / "config/qr_config_nvs.c",
                COMP / "s31_json/s31_json.c", JSON / "cJSON.c", "-lm", "-o", exe],
                check=True, cwd=tmp, env=env)
        subprocess.run([exe], check=True, cwd=tmp, env=env)


if __name__ == "__main__":
    main()
