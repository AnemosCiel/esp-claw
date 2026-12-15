# SPDX-License-Identifier: Apache-2.0
"""Package the installed S31 ESP-SR Chinese MultiNet model for the OTA image."""

from pathlib import Path
import shutil
import struct
import sys
import tempfile
import zlib


def pack(sr: Path, output: Path) -> None:
    sys.path.insert(0, str(sr / "model"))
    from pack_model import pack_models

    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        shutil.copytree(sr / "model" / "multinet_model" / "mn7_cn", root / "mn7_cn")
        # MN7 creates its initial registry from this memory-mapped text. End
        # explicitly at NUL and keep the following model data word aligned.
        (root / "fst").mkdir()
        (root / "fst" / "commands_cn.txt").write_bytes(b"1,da ni ya\n\0")
        vocab = (root / "mn7_cn" / "vocab").read_text(encoding="utf-8").split()
        if not all("▁" + syllable in vocab for syllable in ("da", "ni", "ya")):
            raise ValueError("Missing Chinese wake syllable")
        pack_models(str(root))
        raw = (root / "srmodels.bin").read_bytes()

    if not 0 < len(raw) <= 3 * 1024 * 1024:
        raise ValueError("Unexpected MultiNet model size")
    payload = zlib.compress(raw, level=9)
    # Retain the Espressif license in the firmware, outside the compressed stream.
    output.write_bytes(struct.pack("<II", len(raw), len(payload)) + payload + (sr / "LICENSE").read_bytes())
    print(f"MultiNet7 CN: {len(raw)} bytes in PSRAM, {output.stat().st_size} bytes in flash")


if __name__ == "__main__":
    pack(Path(sys.argv[1]), Path(sys.argv[2]))
