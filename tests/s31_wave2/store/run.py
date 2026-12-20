# SPDX-License-Identifier: Apache-2.0
"""Compile the production store with a threaded RTOS shim, in a private volume."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
STORE = REPO / "application/edge_agent/components/data_store"
CORE = REPO / "components/claw_modules/claw_core"


def main():
    cc = Path(sys.argv[1]).resolve(strict=True)
    scratch = Path(os.environ.get("STORE_TEST_TMP", REPO / ".ci"))
    scratch.mkdir(exist_ok=True)
    env = {**os.environ, "PATH": str(cc.parent) + os.pathsep + os.environ["PATH"]}
    with tempfile.TemporaryDirectory(prefix="wave2-store-", dir=scratch) as work:
        exe = Path(work) / "test_store.exe"
        includes = [STORE, STORE / "include", HERE / "mocks", CORE / "include"]
        sources = [STORE / "data_store.c", STORE / "txn/io.c", STORE / "txn/txn.c",
                   STORE / "txn/catalog.c", STORE / "kv/kv.c", CORE / "src/claw_paths.c",
                   HERE / "mocks/runtime.c", HERE / "test_store.c"]
        cmd = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
               "-DDATA_STORE_TEST", *(f"-I{p}" for p in includes), *sources, "-o", exe]
        subprocess.run(cmd, cwd=work, env=env, check=True, timeout=90)
        Path(work, "isolated-store-test").touch()
        subprocess.run([exe], cwd=work, env=env, check=True, timeout=120)


if __name__ == "__main__":
    main()
