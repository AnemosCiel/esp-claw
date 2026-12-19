# SPDX-License-Identifier: Apache-2.0
"""List or add Lua files on an S31 USB console or an offline DATA directory."""

import argparse
import os
from pathlib import Path
import re
import runpy
import secrets
import stat
import tempfile
import time
import zlib


PACKER = Path(__file__).resolve().parents[1] / "application/edge_agent/components/qwen_realtime/lua/pack_skills.py"
KINDS = {"save-script": "S", "save-lib": "L"}
MAX_SIZE = 4096


def valid_stem(name):
    return (re.fullmatch(r"[a-z][a-z0-9_]{0,31}", name)
            and not re.fullmatch(r"con|nul|prn|aux|com[0-9]|lpt[0-9]", name))


def validate(stem, source):
    if not valid_stem(stem) or stem.startswith("espclaw_"):
        raise ValueError("invalid or reserved Lua name")
    if (not 0 < len(source) <= MAX_SIZE or not source.strip(b" \t\r\n")
            or re.search(rb"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]", source)
            or b"\xef\xbb\xbf" in source):
        raise ValueError("expected 1-4096 bytes of Lua text without BOM")
    try:
        source.decode("utf-8")
    except UnicodeDecodeError:
        raise ValueError("expected UTF-8 Lua text") from None


def serial_command(port, command, stem=None, source=None):
    """Single request on an open serial port with a finite read timeout."""
    prefix = f"@SL1 {secrets.token_hex(4)} ".encode()

    def send(message):
        packet = prefix + message.encode() + b"\n"
        if port.write(packet) != len(packet):
            raise OSError("short USB write")

    def receive():
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            line = port.readline()
            if line.startswith(prefix) and line.endswith(b"\n"):
                row = line[len(prefix):].rstrip(b"\r\n")
                if re.fullmatch(rb"ERR [a-z_]{1,40}", row):
                    raise OSError(row[4:].decode())
                return row
        raise TimeoutError("USB reply timed out; check the file list before retrying")

    def exchange(message, expected):
        send(message)
        if receive() != expected.encode():
            raise OSError("unexpected USB acknowledgement")

    if command == "list":
        send("L")
        entries = []
        while True:
            row = receive()
            if row == f"OK {len(entries)}".encode():
                return entries
            match = re.fullmatch(rb"I ([LS]) ([a-z][a-z0-9_]{0,31})", row)
            if not match:
                raise OSError("incomplete USB file list")
            entry = tuple(value.decode() for value in match.groups())
            if entry in entries or not valid_stem(entry[1]):
                raise OSError("invalid USB file list")
            entries.append(entry)

    validate(stem, source)
    target = f"{KINDS[command]} {stem}"
    exchange(f"B {target}", "NEXT 0")
    for offset in range(0, len(source), 32):
        chunk = source[offset:offset + 32]
        exchange(f"D {offset} {chunk.hex()}", f"NEXT {offset + len(chunk)}")
    crc = zlib.crc32((target + "\n").encode() + source)
    exchange(f"E {len(source)} {crc:08x}", f"OK {len(source)}")
    return []


def kind(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return None
    if getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
        return "link"
    return "dir" if stat.S_ISDIR(info.st_mode) else "file" if stat.S_ISREG(info.st_mode) else "other"


def child(parent, name):
    # A case-sensitive staging directory may later be copied onto FAT.
    matches = [p for p in parent.iterdir() if p.name.casefold() == name.casefold()]
    if len(matches) > 1:
        raise ValueError("ambiguous FAT name")
    return matches[0] if matches else parent / name


def directory(path):
    if kind(path) is None:
        path.mkdir()
    if kind(path) != "dir":
        raise ValueError("expected a directory without links")
    return path


def publish(root, relative, data, *, seed=False):
    for part in relative.parts[:-1]:
        root = directory(child(root, part))
    path = child(root, relative.name)
    existing = kind(path)
    if existing is not None:
        if seed and existing == "file":
            return
        raise ValueError("destination already exists or is unsafe")
    # Publish only a completed file, with no replacement on either platform.
    tmp = tempfile.NamedTemporaryFile(dir=root, delete=False)
    try:
        with tmp:
            tmp.write(data)
            tmp.flush()
            os.fsync(tmp.fileno())
        if os.name == "nt":
            os.rename(tmp.name, path)
        else:
            os.link(tmp.name, path)
    finally:
        Path(tmp.name).unlink(missing_ok=True)


def offline_command(data_root, command, stem=None, source=None):
    if command != "list":
        validate(stem, source)
    data = Path(data_root).absolute()
    if ".." in data.parts:
        raise ValueError("use a DATA path without parent traversal")
    for parent in reversed(data.parents):
        directory(parent)
    scripts = directory(child(directory(data), "scripts"))
    for name, text in runpy.run_path(str(PACKER))["default_files"]().items():
        publish(scripts, Path(name), text.encode(), seed=True)
    if command != "list":
        path = Path("lib", stem, "init.lua") if command == "save-lib" else Path(f"{stem}.lua")
        publish(scripts, path, source)
        return []
    entries = [("S", p.stem) for p in scripts.iterdir()
               if p.suffix == ".lua" and valid_stem(p.stem) and kind(p) == "file"]
    entries.extend(("L", p.name) for p in child(scripts, "lib").iterdir()
                   if valid_stem(p.name) and kind(p) == "dir" and kind(child(p, "init.lua")) == "file")
    return entries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--data-root", type=Path, help="offline DATA directory (contains scripts/)")
    target.add_argument("--port", help="physical USB Serial/JTAG port, e.g. COM12")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list")
    for name in KINDS:
        sub = commands.add_parser(name)
        sub.add_argument("stem")
        sub.add_argument("file", type=Path)
    args = parser.parse_args()
    try:
        stem = source = None
        if args.command != "list":
            if kind(args.file) != "file":
                raise ValueError("expected a regular Lua source file")
            stem = args.stem
            with args.file.open("rb") as stream:
                source = stream.read(MAX_SIZE + 1)
            validate(stem, source)
        if args.data_root is not None:
            entries = offline_command(args.data_root, args.command, stem, source)
        else:
            try:
                import serial
            except ImportError:
                parser.error("USB mode requires pyserial")
            port = serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=2)
            port.dtr = port.rts = False
            port.port = args.port
            with port:
                entries = serial_command(port, args.command, stem, source)
        for category, name in sorted(entries):
            print(category, name)
        if stem:
            print("saved", KINDS[args.command], stem)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
