# SPDX-License-Identifier: Apache-2.0
"""List or add Lua files on an S31 USB console or an offline DATA directory."""

import argparse
import base64
import json
import math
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
MAX_SIZE = 12288
CHUNK = 1024
LIST_KEYS = {"script": "scripts", "lib": "libraries"}


def valid_stem(name):
    return (isinstance(name, str) and re.fullmatch(r"[A-Za-z0-9_]{1,32}", name)
            and not re.fullmatch(r"con|nul|prn|aux|com[0-9]|lpt[0-9]", name.lower()))


def validate(stem, source):
    if not valid_stem(stem) or stem.lower().startswith("espclaw_"):
        raise ValueError("invalid or reserved Lua name")
    if (not isinstance(source, bytes) or not 0 < len(source) <= MAX_SIZE or not source.strip(b" \t\r\n")
            or re.search(rb"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]", source)
            or b"\xef\xbb\xbf" in source):
        raise ValueError("expected 1-12288 bytes of Lua text without BOM")
    try:
        source.decode("utf-8")
    except UnicodeDecodeError:
        raise ValueError("expected UTF-8 Lua text") from None


class DeviceError(OSError):
    """The peer explicitly rejected this request."""


class UnknownResult(OSError):
    """Reconnect and query state before retrying."""


class _Stream:
    """Adapt a caller-owned stream with bounded read/write timeouts to NDJSON."""

    def __init__(self, stream):
        self.stream = stream
        self.buffer = bytearray()

    def send(self, data):
        if self.stream.write(data + b"\n") != len(data) + 1:
            raise OSError("short write")

    def recv(self, deadline):
        while time.monotonic() < deadline:
            end = self.buffer.find(b"\n")
            if end >= 0:
                line = bytes(self.buffer[:end]).removesuffix(b"\r")
                del self.buffer[:end + 1]
                if len(line) > 8192:
                    raise ValueError("oversize response")
                if line.lstrip().startswith(b"{"):
                    return line
                continue  # Boot diagnostics.
            if len(self.buffer) > 8193:
                raise ValueError("oversize response")
            size = max(1, min(8192, getattr(self.stream, "in_waiting", 512)))
            self.buffer.extend(self.stream.read(size))
        raise TimeoutError


def _unique(items):
    obj = dict(items)
    if len(obj) != len(items):
        raise ValueError("duplicate JSON key")
    return obj


def _reject_number(_):
    raise ValueError("non-finite JSON number")


class Client:
    """One caller per connection. Supply a timed byte stream or an EdgeCraft
    link with send(frame_without_LF) and recv(monotonic_deadline) -> frame.
    The caller owns link setup, authentication, timeouts and cleanup.
    """

    def __init__(self, stream, timeout=6):
        if not math.isfinite(timeout) or timeout <= 0:
            raise ValueError("invalid timeout")
        self.link = _Stream(stream) if hasattr(stream, "read") else stream
        self.timeout = timeout
        self.code = None
        self.broken = False

    def _check(self, condition):
        if not condition:
            self.broken = True
            raise UnknownResult("invalid response, reconnect and list before retrying")

    def _exchange(self, method, params):
        if self.broken:
            raise UnknownResult("reconnect and list before retrying")
        rid = secrets.token_hex(12)
        request = dict(v=1, request_id=rid, method=method, params=params)
        raw = json.dumps(request, separators=(",", ":"), allow_nan=False).encode()
        if len(raw) > 4096:
            raise ValueError("request too large")
        deadline = time.monotonic() + self.timeout
        try:
            self.link.send(raw)
            while time.monotonic() < deadline:
                line = self.link.recv(deadline)
                if time.monotonic() >= deadline:
                    raise TimeoutError
                if len(line) > 8192:
                    raise ValueError
                obj = json.loads(line.decode("utf-8"), object_pairs_hook=_unique,
                                 parse_constant=_reject_number)
                if not isinstance(obj, dict) or obj.get("request_id") != rid:
                    continue
                field = "result" if obj.get("ok") else "error"
                if (set(obj) != {"v", "request_id", "ok", field}
                        or type(obj["v"]) is not int or obj["v"] != 1
                        or type(obj["ok"]) is not bool or not isinstance(obj[field], dict)):
                    raise ValueError
                if obj["ok"]:
                    return obj[field]
                code = obj["error"].get("code")
                if not isinstance(code, str) or not re.fullmatch("[A-Z0-9_]{1,48}", code):
                    raise ValueError
                break
            else:
                raise TimeoutError
        except (OSError, ValueError, RecursionError) as exc:
            self.broken = True
            error = TimeoutError if isinstance(exc, TimeoutError) else UnknownResult
            raise error("unknown result, reconnect and list before retrying") from exc
        raise DeviceError(code)

    def device_info(self):
        info = self._exchange("device.info", {})
        code = info.get("code")
        self._check(info.get("phase") == "local" and info.get("firmware") == "esp-claw"
                    and isinstance(code, str) and re.fullmatch("[0-9a-f]{64}", code)
                    and self.code in (None, code))
        self.code = code
        return info

    def _command(self, line):
        raw = line.encode()
        if not 1 <= len(raw) <= 2176 or any(c in line for c in "\r\n\0"):
            raise ValueError("invalid command")
        if self.code is None:
            self.device_info()
        b64 = base64.b64encode(raw).decode("ascii")
        result = self._exchange("fleet.command", {"parts": [b64[i:i+120] for i in range(0, len(b64), 120)]})
        if "error" in result:
            code = result["error"]
            self._check(isinstance(code, str) and re.fullmatch("[a-zA-Z0-9_]{1,64}", code))
            raise DeviceError(code)
        return result

    def list_files(self, category):
        if category not in LIST_KEYS:
            raise ValueError("expected script or lib")
        result = self._command(f"{category} list")
        names = result.get(LIST_KEYS[category])
        self._check(isinstance(names, list) and all(valid_stem(n) for n in names)
                    and len({n.lower() for n in names}) == len(names))
        if category == "script":
            self._check(result.get("selected") == "")
        return result

    def upload(self, category, name, source):
        if category not in LIST_KEYS:
            raise ValueError("expected script or lib")
        validate(name, source)

        def transfer(line, expected):
            offset = self._command(f"{category} {line}").get("offset")
            self._check(type(offset) is int and offset == expected)

        transfer(f"begin {name} {len(source)} {zlib.crc32(source):08x}", 0)
        for start in range(0, len(source), CHUNK):
            chunk = source[start:start + CHUNK]
            transfer(f"data {start} {chunk.hex()}", start + len(chunk))
        result = self._command(f"{category} commit")
        self._check(result.get("name") == name and type(result.get("source_bytes")) is int
                    and result["source_bytes"] == len(source))
        return result


def serial_command(port, command, stem=None, source=None):
    """Compatibility API for an already-open port with finite read/write timeouts."""
    client = Client(port)
    if command == "list":
        return [(KINDS["save-" + category], name) for category, key in LIST_KEYS.items()
                for name in client.list_files(category)[key]]
    client.upload(command.removeprefix("save-"), stem, source)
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
    target.add_argument("--port", "--usb", help="physical USB Serial/JTAG port, e.g. COM12")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list")
    fleet = commands.add_parser("fleet")
    fleet.add_argument("category", choices=LIST_KEYS)
    fleet.add_argument("action", choices=["list"])
    for name in KINDS:
        sub = commands.add_parser(name, aliases=[name[5:] + "-upload"])
        sub.add_argument("stem")
        sub.add_argument("file", type=Path)
    args = parser.parse_args()
    try:
        stem = source = None
        upload = args.command.endswith("-upload")
        command = "save-" + args.command[:-7] if upload else args.command
        if command in KINDS:
            if kind(args.file) != "file":
                raise ValueError("expected a regular Lua source file")
            stem = args.stem
            with args.file.open("rb") as stream:
                source = stream.read(MAX_SIZE + 4).removeprefix(b"\xef\xbb\xbf")
            validate(stem, source)
        if args.data_root is not None:
            entries = offline_command(args.data_root, "list" if command == "fleet" else command, stem, source)
            if command == "fleet":
                flag = KINDS["save-" + args.category]
                result = {LIST_KEYS[args.category]: sorted(n for f, n in entries if f == flag)}
                if args.category == "script":
                    result["selected"] = ""
            elif upload:
                result = {"name": stem, "source_bytes": len(source)}
        else:
            try:
                import serial
            except ImportError:
                raise ValueError("USB mode requires pyserial") from None
            port = serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=2)
            port.dtr = port.rts = False
            port.port = args.port
            with port:
                if command == "fleet":
                    result = Client(port).list_files(args.category)
                elif upload:
                    result = Client(port).upload(command[5:], stem, source)
                else:
                    entries = serial_command(port, command, stem, source)
        if command == "fleet" or upload:
            print(json.dumps({"ok": True, "result": result}, separators=(",", ":")))
            return
        for category, name in sorted(entries):
            print(category, name)
        if stem:
            print("saved", KINDS[args.command], stem)
    except (OSError, ValueError) as error:
        if args.command == "fleet" or upload:
            if isinstance(error, DeviceError):
                code, status = str(error), 2
            elif isinstance(error, (UnknownResult, TimeoutError)):
                code, status = "UNKNOWN_RESULT", 3
            else:
                code, status = type(error).__name__, 1
            print(json.dumps({"ok": False, "error": {"code": code}}, separators=(",", ":")))
            raise SystemExit(status)
        parser.error(str(error))


if __name__ == "__main__":
    main()
