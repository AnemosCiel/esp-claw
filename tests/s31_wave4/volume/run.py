# SPDX-License-Identifier: Apache-2.0
"""Build production volume + DATA/transaction code in a private scratch directory."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
COMP = ROOT / "application/edge_agent/components"
CONFIG = COMP / "qwen_realtime/config"
STORE = COMP / "data_store"
CORE = ROOT / "components/claw_modules/claw_core"
MOCK = ROOT / "tests/s31_wave2/store/mocks"


def main():
    cc = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a C11 compiler with pthread support")
    env = dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="s31-volume4-") as tmp:
        work = Path(tmp)
        exe = work / "volume4.exe"

        def run(*args):
            return subprocess.run(args, env=env, cwd=work, timeout=60, check=True,
                                  text=True, stdout=subprocess.PIPE).stdout

        flags = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2"]
        for option in ([], ["-DS31_WAVE4=0"]):
            run(*flags, *option, "-c", CONFIG / "qr_volume.c", "-o", work / "off.o")
        includes = [CONFIG, MOCK, STORE, STORE / "include", CORE / "include"]
        run(*flags, "-pthread", "-DS31_WAVE4=1", "-DDATA_STORE_TEST",
            *(f"-I{p}" for p in includes), CONFIG / "qr_volume.c", HERE / "test_volume.c",
            *(STORE / name for name in ("data_store.c", "txn/txn.c", "txn/io.c",
                                        "txn/catalog.c", "kv/kv.c")),
            CORE / "src/claw_paths.c", MOCK / "runtime.c", "-o", exe)
        (work / "volume").mkdir()
        total = 0
        for phase in ("exercise", "recover", "corrupt", "unavailable"):
            result = run(exe, phase)
            m = re.fullmatch(r"checks=([1-9]\d*)\n", result)
            if not m:
                raise ValueError(f"{phase}: unexpected result {result!r}")
            total += int(m[1])
    print(f"volume4: {total}/{total} checks PASS")


if __name__ == "__main__":
    main()
