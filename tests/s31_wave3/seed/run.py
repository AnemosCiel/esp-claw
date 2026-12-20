# SPDX-License-Identifier: Apache-2.0
"""Check the production boot adapter against a case-insensitive catalog double."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
COMP = ROOT / "application/edge_agent/components"
LUA = COMP / "qwen_realtime/lua"


def run(tmp):
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or "D:/msys64/ucrt64/bin/gcc.exe"
    cc = Path(shutil.which(cc) or cc).resolve(strict=True)
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    files = runpy.run_path(str(ROOT / "scripts/s31_factory/build.py"))["payload"]()
    for rel, data in files.items():
        target = tmp / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
    subprocess.run([sys.executable, "-B", LUA / "pack_skills.py", LUA / "skills",
                    tmp / "qr_skill_bundle.h"], cwd=tmp, check=True)
    includes = [tmp, LUA, ROOT / "tests/qwen_realtime/config_mocks",
                ROOT / "components/claw_modules/claw_core/include",
                COMP / "skill_registry/include", COMP / "data_store/include"]
    flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
             *(f"-I{path}" for path in includes)]
    adapter = LUA / "qr_script_store.c"
    for defs in ([], ["-DQR_SCRIPT_DATA_STORE=1", "-DS31_WAVE3=0"]):
        subprocess.run([*flags, *defs, "-c", adapter, "-o", tmp / "legacy.o"],
                       env=env, cwd=tmp, check=True)
    exe = tmp / "seed3.exe"
    subprocess.run([*flags, "-DS31_WAVE3=1", "-DQR_SCRIPT_DATA_STORE=1", adapter,
                    HERE / "test_seed.c", "-o", exe], env=env, cwd=tmp, check=True)
    subprocess.run([exe], env=env, cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s31-seed3-") as directory:
        run(Path(directory))
