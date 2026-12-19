# SPDX-License-Identifier: Apache-2.0
"""Build the shared parser against the firmware's actual cJSON sources."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application" / "edge_agent"
COMPONENT = APP / "components" / "s31_json"


def main():
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        raise SystemExit("Set HOST_CC to a native C11 compiler")
    compilers = shutil.which(cc)
    if compilers:
        os.environ["PATH"] = str(Path(compilers).parent) + os.pathsep + os.environ["PATH"]
    candidates = [APP / "managed_components" / "espressif__cjson" / "cJSON"]
    if os.environ.get("IDF_PATH"):
        candidates.append(Path(os.environ["IDF_PATH"]) / "components" / "json" / "cJSON")
    cjson = next((p for p in candidates if (p / "cJSON.c").is_file()), None)
    if cjson is None:
        raise SystemExit("Resolve espressif/cjson in edge_agent or set IDF_PATH with components/json/cJSON")
    with tempfile.TemporaryDirectory(prefix="s31-json-") as temp:
        exe = Path(temp) / "test_json.exe"
        subprocess.run([
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread",
            "-I", COMPONENT / "include", "-I", cjson, HERE / "test_json.c",
            COMPONENT / "s31_json.c", cjson / "cJSON.c", "-lm", "-o", exe,
        ], check=True)
        subprocess.run([exe], check=True, timeout=30)


if __name__ == "__main__":
    main()
