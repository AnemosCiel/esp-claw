# SPDX-License-Identifier: Apache-2.0
"""Package the installed S31 ESP-SR Chinese MultiNet model for the OTA image."""

from pathlib import Path
import shutil
import struct
import sys
import tempfile
import zlib


def pack(sr: Path, output: Path, variant: str = "s31") -> None:
    sys.path.insert(0, str(sr / "model"))
    from pack_model import pack_models

    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        shutil.copytree(sr / "model" / "multinet_model" / "mn7_cn", root / "mn7_cn")
        # MN7 creates its initial registry from this memory-mapped text. End
        # explicitly at NUL and keep the following model data word aligned.
        (root / "fst").mkdir()
        wake = {"s31": "qian wen da xiao jie", "compat": "da xiao jie"}[variant]
        phrases = (wake, "deng yi xia", "zan ting", "ting yi xia")
        commands = "".join(f"{i},{phrase}\n" for i, phrase in enumerate(phrases, 1)).encode("ascii")
        (root / "fst" / "commands_cn.txt").write_bytes(commands + bytes(4 - len(commands) % 4))
        vocab = set((root / "mn7_cn" / "vocab").read_text(encoding="utf-8").split())
        if not all("▁" + syllable in vocab for phrase in phrases for syllable in phrase.split()):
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
    pack(Path(sys.argv[1]), Path(sys.argv[2]), *sys.argv[3:])
