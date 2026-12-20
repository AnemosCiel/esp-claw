# SPDX-License-Identifier: Apache-2.0
"""Run Wave 3 runtime tests with the real Fleet workers and the Wave 2 wire fixture."""
from pathlib import Path
import runpy
import tempfile


if __name__ == "__main__":
    fixture = Path(__file__).resolve().parents[2] / "s31_wave2/runtime/run.py"
    with tempfile.TemporaryDirectory(prefix="s31-wave3-runtime-") as directory:
        runpy.run_path(str(fixture))["run"](Path(directory), wave3=True)
