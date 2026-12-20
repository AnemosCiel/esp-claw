# SPDX-License-Identifier: Apache-2.0
"""Run the real profile and threaded DATA owner against a private host volume."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
CONFIG = APP / "components/qwen_realtime/config"
STORE = APP / "components/data_store"
JSON = APP / "components/s31_json"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
CORE = ROOT / "components/claw_modules/claw_core"
W2 = ROOT / "tests/s31_wave2"
MOCKS = W2 / "store/mocks"


def main():
    cc = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a native C11 compiler with pthread support")
    env = dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="s31-memory4-") as temp:
        work = Path(temp)
        exe = work / "memory4.exe"
        includes = [CONFIG, STORE, STORE / "include", JSON / "include", CJSON,
                    CORE / "include", MOCKS, ROOT / "tests/qwen_realtime/profile_mocks"]
        sources = [CONFIG / "qr_profile.c", CONFIG / "qr_profile_nvs.c", CONFIG / "qr_memory.c",
                   CONFIG / "qr_volume.c", JSON / "s31_json.c", CJSON / "cJSON.c",
                   CORE / "src/claw_paths.c",
                   STORE / "data_store.c", STORE / "txn/io.c", STORE / "txn/txn.c",
                   STORE / "txn/catalog.c", STORE / "kv/kv.c", MOCKS / "runtime.c",
                   W2 / "mount/profile_case.c", HERE / "test_memory.c"]
        cmd = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
               "-DS31_WAVE4=1", "-DCONFIG_QWEN_REALTIME_ONLY=1", "-DDATA_STORE_TEST",
               *(f"-I{p}" for p in includes), *sources, "-lm", "-o", exe]
        subprocess.run(cmd, cwd=work, env=env, check=True, timeout=90)
        (work / "volume").mkdir()
        untracked = work / "untracked"
        (untracked / "state").mkdir(parents=True)
        for slot in ("j0.bin", "j1.bin"):
            (untracked / "state" / slot).write_bytes(bytes(4096))
        (untracked / "profile").mkdir()
        (untracked / "profile/volume.json").write_bytes(b"37")
        total = 0
        for mode in ("exercise", "reopen"):
            result = subprocess.run([exe, mode], cwd=work, env=env, check=True,
                                    stdout=subprocess.PIPE, timeout=60)
            total += int(result.stdout)
        print(f"memory4: {total}/{total} checks PASS")


if __name__ == "__main__":
    main()
