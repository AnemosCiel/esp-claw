# SPDX-License-Identifier: Apache-2.0
"""Four independent boots of one factory image on the Wave 2 IDF FatFs shim."""

import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("wave2_mount", HERE.parents[1] / "s31_wave2/mount/run.py")
mount = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mount)


def run(work):
    mount.OUT = work
    exe = mount.compile_host(fixture=HERE / "test_catalog.c")
    files = mount.factory.payload()
    image = mount.factory.build(files)
    with (work / "factory.bin").open("wb") as out:
        for rel, body in sorted(files.items()):
            if rel.startswith(("scripts/", "skills/")):
                out.write(rel.encode("ascii") + b"\n" + struct.pack("<I", len(body)) + body)

    checks = 0
    clusters = None
    for phase in ("create", "txn_cut", "recover", "deleted"):
        (work / "case.bin").write_bytes(image)
        output = work / "after.bin"
        output.unlink(missing_ok=True)
        result = subprocess.run([exe, phase], cwd=work, check=True, text=True,
                                stdout=subprocess.PIPE, timeout=30)
        metrics = re.fullmatch(r"clusters=(\d+,\d+) checks=([1-9]\d*)\n", result.stdout)
        if not metrics:
            raise ValueError(f"{phase}: invalid fixture output {result.stdout!r}")
        if clusters is not None and metrics[1] != clusters:
            raise ValueError(f"{phase}: journal clusters changed")
        clusters = metrics[1]
        after = output.read_bytes()
        if len(after) != len(image) or (after == image) != (phase == "deleted"):
            raise ValueError(f"{phase}: unexpected flash changes")
        checks += int(metrics[2])
        image = after
    return checks


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s31-wave3-store-") as tmp:
        total = run(Path(tmp))
    print(f"store3: {total}/{total} checks PASS")
