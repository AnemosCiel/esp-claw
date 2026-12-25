# SPDX-License-Identifier: Apache-2.0
"""Package the installed ESP-SR models for the selected OTA image."""

import argparse
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import zlib


def align_s31(raw: bytes) -> bytes:
    # srmodel_load points directly into PSRAM. The SDK writes payloads in
    # filesystem order, so move tensors before the variable-length metadata.
    # Header (472) + terminated commands (40) puts the first tensor at 512.
    order = [b"commands_cn.txt", b"wn10_data_p1", b"wn10_data_p2", b"mn7_index", b"mn7_data"]
    pos, entries = 4, []
    for _ in range(struct.unpack_from("<I", raw)[0]):
        count = struct.unpack_from("<I", raw, pos + 32)[0]
        pos += 36
        for _ in range(count):
            name, start, size = struct.unpack_from("<32sII", raw, pos)
            name = name.rstrip(b"\0")
            entries.append((order.index(name) if name in order else len(order), pos, start, size))
            pos += 40
    image = bytearray(raw[:pos])
    for _, pos, start, size in sorted(entries):
        struct.pack_into("<I", image, pos + 32, len(image))
        image.extend(raw[start:start + size])
    return bytes(image)


def pack(sr: Path, output: Path, s31: bool = False) -> None:
    sys.path.insert(0, str(sr / "model"))
    from pack_model import pack_models

    with tempfile.TemporaryDirectory() as scratch:
        root = Path(scratch)
        shutil.copytree(sr / "model" / "multinet_model" / "mn7_cn", root / "mn7_cn")
        # MN7 creates its initial registry from this memory-mapped text. End
        # explicitly at NUL and keep the following model data word aligned.
        (root / "fst").mkdir()
        phrases = ("da xiao jie", "deng yi xia", "zan ting", "ting yi xia")
        if s31:
            shutil.copytree(sr / "model" / "wakenet_model" / "wn10_sophia", root / "wn10_sophia")
            phrases = phrases[1:]
        commands = "".join(f"{i},{phrase}\n" for i, phrase in enumerate(phrases, 1)).encode("ascii")
        (root / "fst" / "commands_cn.txt").write_bytes(commands + bytes(4 - len(commands) % 4))
        vocab = set((root / "mn7_cn" / "vocab").read_text(encoding="utf-8").split())
        if not all("▁" + syllable in vocab for phrase in phrases for syllable in phrase.split()):
            raise ValueError("Missing Chinese wake syllable")
        pack_models(str(root))
        raw = (root / "srmodels.bin").read_bytes()
        if s31:
            raw = align_s31(raw)

    if not 0 < len(raw) <= (4 if s31 else 3) * 1024 * 1024:
        raise ValueError("Unexpected ESP-SR model size")
    payload = zlib.compress(raw, level=9)
    # Retain the Espressif license in the firmware, outside the compressed stream.
    output.write_bytes(struct.pack("<II", len(raw), len(payload)) + payload + (sr / "LICENSE").read_bytes())
    models = "WakeNet10 Sophia + MultiNet7 CN" if s31 else "MultiNet7 CN"
    print(f"{models}: {len(raw)} bytes in PSRAM, {output.stat().st_size} bytes in flash")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("sr", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--s31", action="store_true")
    pack(**vars(parser.parse_args()))
