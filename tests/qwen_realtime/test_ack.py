# SPDX-License-Identifier: Apache-2.0
"""Round-trip official recordings and synthetic signals through the packer and C renderer."""

import math
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import wave


HERE = Path(__file__).resolve().parent
AUDIO = HERE.parents[1] / "application/edge_agent/components/qwen_realtime/audio"
packer = runpy.run_path(str(AUDIO / "pack_ack.py"))
build = packer["build"]
NAMES = ("Momo-interrupt.wav", "Cici-interrupt.wav", "Tina-interrupt.wav")
checks = 0


def check(ok, message):
    global checks
    if not ok:
        raise AssertionError(message)
    checks += 1


def rejected(directory):
    try:
        build(directory)
    except (ValueError, wave.Error, EOFError):
        check(True, "")
        return
    raise AssertionError("invalid clip set accepted")


def write_wav(path, pcm, rate=16000, channels=1, width=2):
    with wave.open(str(path), "wb") as wav:
        wav.setparams((channels, width, rate, 0, "NONE", ""))
        wav.writeframes(struct.pack(f"<{len(pcm)}h", *pcm))


def signal(slot, count):
    frequency = 220 + slot * 117
    return [int(12000 * math.sin(2 * math.pi * frequency * i / 16000)) for i in range(count)]


def round_trip(root, lengths):
    directory = root / "ack"
    originals = [signal(i, length) for i, length in enumerate(lengths)]
    for name, pcm in zip(NAMES, originals):
        write_wav(directory / name, pcm)
    verify_render(root, directory, originals)


def verify_render(root, directory, originals):
    global checks
    lengths = [len(pcm) for pcm in originals]
    payload = build(directory)
    check(payload == build(directory), "non-reproducible packet")
    check(payload[:10] == struct.pack("<4s3H", b"QRA2", *lengths), "wrong event order or sample count")
    check(len(payload) == 10 + sum((n + 255) // 256 * 132 for n in lengths) <= 61440, "flash budget")
    packet, decoded = root / "test.bin", root / "decoded.pcm"
    packet.write_bytes(payload)
    result = subprocess.run([str(root / "test_ack.exe"), str(packet), str(decoded)],
                            check=True, stdout=subprocess.PIPE, text=True)
    checks += int(result.stdout.strip())
    output = decoded.read_bytes()
    check(len(output) == sum(lengths) * 2, "wrong decoded length")
    offset = 0
    for name, pcm in zip(NAMES, originals):
        rendered = struct.unpack_from(f"<{len(pcm)}h", output, offset)
        offset += len(pcm) * 2
        check(rendered[::256] == tuple(pcm[::256]), f"{name} block predictors")
        # Compare the entire decoded clip with its intended voice/event.
        noise = sum((a - b) ** 2 for a, b in zip(pcm, rendered))
        check(100 * noise < sum(x * x for x in pcm), f"{name} SNR below 20 dB")


def run_checks(root, cc):
    directory = root / "ack"
    check(build(directory) == b"QRA0", "missing directory must select the tone")
    directory.mkdir()
    check(build(directory) == b"QRA0", "empty directory must select the tone")
    first = directory / NAMES[0]
    write_wav(first, signal(0, 1280))
    rejected(directory)
    subprocess.run([str(cc), "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
                    "-I", str(AUDIO), str(HERE / "test_ack.c"), str(AUDIO / "qr_ack.c"),
                    "-o", str(root / "test_ack.exe")], check=True)
    official = AUDIO / "ack"
    check(official.is_dir() and {p.name for p in official.glob("*-interrupt.wav")} == set(NAMES),
          "official firmware requires all three interruption WAVs")
    verify_render(root, official, [packer["read_pcm"](official / name) for name in NAMES])
    round_trip(root, [1280, 1281, 1791])
    round_trip(root, [2903, 5119, 19200])
    round_trip(root, [19200] * 3)
    before = build(directory)
    (directory / "Tina-wake.wav").write_bytes(b"unused")
    check(build(directory) == before, "archived wake prompt affected firmware")
    original = first.read_bytes()
    extra = directory / "Serena-wake.wav"
    extra.write_bytes(original)
    rejected(directory)
    extra.unlink()
    first.rename(extra)
    rejected(directory)
    extra.rename(first)
    for data in (original[:-1], b"invalid WAV", bytes(65537), (directory / NAMES[1]).read_bytes()):
        first.write_bytes(data)
        rejected(directory)
    for pcm in ([], [0] * 1280, [12345] * 1280, signal(0, 1279), signal(0, 19201)):
        write_wav(first, pcm)
        rejected(directory)
    for options in (dict(rate=24000), dict(channels=2), dict(width=1)):
        write_wav(first, signal(0, 4096), **options)
        rejected(directory)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        run_checks(Path(tmp), Path(sys.argv[1]).resolve())
    print(f"ack: {checks}/{checks} checks PASS")
