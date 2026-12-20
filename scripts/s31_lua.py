# SPDX-License-Identifier: Apache-2.0
"""Manage S31 files, instances and diagnostics over USB, or stage Lua files offline."""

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
LIST_KEYS = {"script": "scripts", "lib": "libraries", "skill": "skills"}
LIMITS = {"script": MAX_SIZE, "lib": MAX_SIZE, "skill": 1024}
UINT64 = (1 << 64) - 1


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

    def __init__(self, message, observed=None):
        super().__init__(message)
        self.observed = observed


class _Stream:
    """Adapt a caller-owned stream with bounded read/write timeouts to NDJSON."""

    def __init__(self, stream):
        self.stream = stream
        self.buffer = bytearray()

    def send(self, data, deadline):
        pending = data + b"\n"
        while pending:
            if time.monotonic() >= deadline:
                raise TimeoutError
            count = self.stream.write(pending)
            if type(count) is not int or not 0 <= count <= len(pending):
                raise OSError("invalid write count")
            if count == 0:
                time.sleep(0.001)
            pending = pending[count:]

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
            chunk = self.stream.read(size)
            if not isinstance(chunk, (bytes, bytearray)) or len(chunk) > size:
                raise OSError("invalid read")
            if not chunk:
                if getattr(self.stream, "is_open", True) is False:
                    raise EOFError
                time.sleep(0.001)
            self.buffer.extend(chunk)
        raise TimeoutError


def _unique(items):
    obj = dict(items)
    if len(obj) != len(items):
        raise ValueError("duplicate JSON key")
    return obj


def _reject_number(_):
    raise ValueError("expected an integer")


def _uint(value, limit=UINT64):
    return type(value) is int and 0 <= value <= limit


def _decimal(value, zero=True):
    return (isinstance(value, str) and re.fullmatch(r"0|[1-9][0-9]{0,19}", value)
            and int(value) <= UINT64 and (zero or value != "0"))


def _revision(value, zero=True):
    if _uint(value):
        value = str(value)
    if not _decimal(value, zero):
        raise ValueError("invalid revision or cursor")
    return value


def _file(category, name):
    if not isinstance(category, str) or category not in LIST_KEYS or not valid_stem(name):
        raise ValueError("invalid category or filename")


def _source(category, name, source):
    _file(category, name)
    validate(name, source)
    if len(source) > LIMITS[category]:
        raise ValueError("skill manifest exceeds 1024 bytes")


def _crc(source):
    return f"{zlib.crc32(source):08x}"


class Client:
    """One caller per connection. Supply a timed byte stream or an EdgeCraft
    link with send(frame_without_LF) and recv(monotonic_deadline) -> frame.
    The caller owns link setup, authentication, timeouts and cleanup.
    An optional reconnect() callback returns a replacement authorized link.
    After a failed exchange, call client.reconnect(new_link) before issuing
    further commands. An unacknowledged mutation is never replayed. Upload
    can reconcile a lost commit ACK by verifying the new revision and bytes.
    """

    def __init__(self, stream, timeout=6, reconnect=None, *, expected_code=None):
        if type(timeout) not in (int, float) or not math.isfinite(timeout) or timeout <= 0:
            raise ValueError("invalid timeout")
        if expected_code is not None and (not isinstance(expected_code, str)
                                          or not re.fullmatch("[0-9a-f]{64}", expected_code)):
            raise ValueError("invalid device code")
        self.link = _Stream(stream) if hasattr(stream, "read") else stream
        self.timeout = timeout
        self._expected_code = expected_code
        self.code = None
        self.broken = False
        self._reopen = reconnect
        self._stream = stream

    def reconnect(self, stream=None):
        """Re-handshake a replacement link and pin the original device code."""
        self.broken = True
        if stream is None:
            stream = self._reopen() if self._reopen else self._stream
        if stream is None:
            raise OSError("reconnect returned no link")
        self._stream = stream
        self.link = _Stream(stream) if hasattr(stream, "read") else stream
        try:
            self.broken = False
            return self.device_info()
        except (OSError, ValueError, EOFError):
            self.broken = True
            raise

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
        sync = method == "device.info" and isinstance(self.link, _Stream)
        try:
            if isinstance(self.link, _Stream):
                # Reopening USB need not reset the MCU's RX buffer. Poison
                # any unterminated command before LF, even on a new handle.
                if sync:
                    self.link.send(b"!", deadline)
                self.link.send(raw, deadline)
            else:
                self.link.send(raw)
            while time.monotonic() < deadline:
                line = self.link.recv(deadline)
                if time.monotonic() >= deadline:
                    raise TimeoutError
                if not isinstance(line, (bytes, bytearray)) or not 1 <= len(line) <= 8192:
                    raise ValueError
                try:
                    obj = json.loads(line.decode("utf-8"), object_pairs_hook=_unique,
                                     parse_constant=_reject_number, parse_float=_reject_number)
                except ValueError:
                    # A previous partial reply may precede the invalidator's
                    # error on the same line. Never relax current ACK checks.
                    if sync and rid.encode() not in line:
                        continue
                    raise
                if not isinstance(obj, dict) or obj.get("request_id") != rid:
                    continue
                field = "result" if obj.get("ok") else "error"
                if (set(obj) != {"v", "request_id", "ok", field}
                        or type(obj["v"]) is not int or obj["v"] != 1
                        or type(obj["ok"]) is not bool or not isinstance(obj[field], dict)):
                    raise ValueError
                if obj["ok"]:
                    result = obj[field]
                    if "error" not in result:
                        return result
                    code = result["error"]
                    if not isinstance(code, str) or not re.fullmatch("[a-zA-Z0-9_]{1,64}", code):
                        raise ValueError
                    break
                code = obj["error"].get("code")
                if not isinstance(code, str) or not re.fullmatch("[A-Z0-9_]{1,48}", code):
                    raise ValueError
                break
            else:
                raise TimeoutError
        except (OSError, EOFError, ValueError, RecursionError) as exc:
            self.broken = True
            error = TimeoutError if isinstance(exc, TimeoutError) else UnknownResult
            raise error("unknown result, reconnect and list before retrying") from exc
        if code in ("HANDSHAKE_REQUIRED", "NOT_READY", "SESSION_REQUIRED"):
            self.broken = True
        raise DeviceError(code)

    def device_info(self):
        info = self._exchange("device.info", {})
        code = info.get("code")
        self._check(info.get("phase") == "local" and info.get("firmware") == "esp-claw"
                    and isinstance(code, str) and re.fullmatch("[0-9a-f]{64}", code)
                    and self.code in (None, code) and self._expected_code in (None, code))
        self.code = code
        return info

    def _command(self, line):
        if not isinstance(line, str):
            raise ValueError("invalid command")
        raw = line.encode()
        if not 1 <= len(raw) <= 2176 or any(c in line for c in "\r\n\0"):
            raise ValueError("invalid command")
        if self.code is None:
            self.device_info()
        b64 = base64.b64encode(raw).decode("ascii")
        return self._exchange("fleet.command", {"parts": [b64[i:i+120] for i in range(0, len(b64), 120)]})

    def _entry(self, category, item, name=None):
        self._check(isinstance(item, dict) and valid_stem(item.get("name"))
                    and (name is None or item["name"] == name)
                    and _decimal(item.get("rev"), zero=False)
                    and _uint(item.get("source_bytes"), LIMITS[category]) and item["source_bytes"]
                    and isinstance(item.get("crc32"), str)
                    and re.fullmatch("[0-9a-fA-F]{8}", item["crc32"]))
        return item

    def list_page(self, category, cursor=0, rev=None):
        if not isinstance(category, str) or (category not in LIST_KEYS and category != "cap"):
            raise ValueError("invalid category")
        if not _uint(cursor):
            raise ValueError("invalid cursor")
        line = f"{category} list"
        if cursor or rev is not None:
            line += f" {cursor}"
        if rev is not None:
            rev = _revision(rev)
            line += f" {rev}"
        page = self._command(line)
        if category != "cap":
            key = LIST_KEYS[category]
            names = page.get(key)
            self._check(isinstance(names, list) and all(valid_stem(n) for n in names)
                        and len({n.lower() for n in names}) == len(names))
            if category == "script":
                self._check(page.get("selected") == "")
            legacy = {key, "selected"} if category == "script" else {key}
            if category != "skill" and not cursor and rev is None and set(page) == legacy:
                return page
        rows = page.get("capabilities" if category == "cap" else "items")
        self._check(isinstance(rows, list) and len(rows) <= 12 and _decimal(page.get("rev"))
                    and (rev is None or page["rev"] == rev) and _uint(page.get("next"))
                    and (not page["next"] or (rows and page["next"] == cursor + len(rows))))
        if category == "cap":
            for row in rows:
                self._check(isinstance(row, dict) and isinstance(row.get("name"), str)
                            and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_.]{0,95}", row["name"])
                            and row.get("mode") == "fleet" and _uint(row.get("requires"), 0xffffffff))
        else:
            self._check([self._entry(category, row)["name"] for row in rows] == names
                        and all(int(row["rev"]) <= int(page["rev"]) for row in rows))
        return page

    def _pages(self, category):
        page = self.list_page(category)
        if "next" not in page:
            return page
        field = "capabilities" if category == "cap" else "items"
        rows, seen = [], set()
        while True:
            for row in page[field]:
                key = row["name"].lower()
                self._check(key not in seen)
                seen.add(key)
                rows.append(row)
            self._check(len(rows) <= (1024 if category == "cap" else 72))
            if not page["next"]:
                page[field] = rows
                if category != "cap":
                    page[LIST_KEYS[category]] = [row["name"] for row in rows]
                return page
            page = self.list_page(category, page["next"], page["rev"])

    def list_files(self, category):
        if not isinstance(category, str) or category not in LIST_KEYS:
            raise ValueError("expected script, lib or skill")
        return self._pages(category)

    def cap_list(self):
        return self._pages("cap")

    def info(self, category, name):
        _file(category, name)
        return self._entry(category, self._command(f"{category} info {name}"), name)

    def read_chunk(self, category, name, offset, rev):
        _file(category, name)
        if not _uint(offset, LIMITS[category]):
            raise ValueError("invalid offset")
        rev = _revision(rev, zero=False)
        result = self._command(f"{category} read {name} {offset} {rev}")
        self._entry(category, result, name)
        data = result.get("data")
        self._check(result["rev"] == rev and _uint(result.get("offset")) and result["offset"] == offset
                    and isinstance(data, str) and re.fullmatch(r"(?:[0-9a-f]{2}){0,1024}", data)
                    and _uint(result.get("next"), result["source_bytes"])
                    and result["next"] == offset + len(data) // 2
                    and (data or offset == result["source_bytes"]))
        return result

    def _read(self, category, meta):
        body = bytearray()
        while len(body) < meta["source_bytes"]:
            part = self.read_chunk(category, meta["name"], len(body), meta["rev"])
            self._check(part["source_bytes"] == meta["source_bytes"]
                        and part["crc32"].lower() == meta["crc32"].lower())
            body.extend(bytes.fromhex(part["data"]))
        self._check(_crc(body) == meta["crc32"].lower())
        return bytes(body)

    def download(self, category, name, rev=None):
        """Return (metadata, verified bytes) pinned to one revision."""
        if rev is not None:
            rev = _revision(rev, zero=False)
        meta = self.info(category, name)
        if rev is not None and meta["rev"] != rev:
            raise DeviceError("rev_conflict")
        return meta, self._read(category, meta)

    def read(self, category, name, rev=None):
        return self.download(category, name, rev)[1]

    def abort(self, category):
        if not isinstance(category, str) or category not in LIST_KEYS:
            raise ValueError("invalid category")
        result = self._command(f"{category} abort")
        self._check(result.get("aborted") is True)
        return result

    def _unconfirmed(self, operation, categories, name):
        # The wire API exposes no tombstone revision. Absence cannot prove
        # a specific delete, nor can a partial transfer certify a commit.
        observed = {}
        try:
            self.reconnect()
            for category in categories:
                try:
                    meta = self.info(category, name)
                except DeviceError as error:
                    if str(error) != "not_found":
                        raise
                    observed[category] = None
                else:
                    self._read(category, meta)
                    observed[category] = {k: meta[k] for k in ("rev", "source_bytes", "crc32")}
        except (OSError, ValueError, EOFError) as error:
            self.broken = True
            raise UnknownResult(f"{operation} unconfirmed, state unavailable") from error
        raise UnknownResult(f"{operation} unconfirmed, inspect current revisions", observed)

    def _recover_commit(self, files, name, before):
        # A dropped commit reply must never result in a second begin or commit.
        # Verify immutable bytes as well as metadata, including both halves of a pair.
        try:
            self.reconnect()
            if before is None:
                raise UnknownResult("legacy upload cannot be verified")
            recovered = None
            for category, source in files:
                meta = self.info(category, name)
                self._check(int(meta["rev"]) > int(before)
                            and (recovered is None or meta["rev"] == recovered["rev"])
                            and meta["source_bytes"] == len(source)
                            and meta["crc32"].lower() == _crc(source)
                            and self._read(category, meta) == source)
                if recovered is None:
                    recovered = meta
            return dict(recovered, reconciled=True)
        except (OSError, EOFError, ValueError) as exc:
            self.broken = True
            raise UnknownResult("commit unconfirmed, inspect revisions before retrying") from exc

    def upload(self, category, name, source, expected_rev=None, skill=None, skill_expected_rev="0"):
        """Create by default. Pass a live revision to replace, and skill bytes for a pair."""
        _source(category, name, source)
        expected = _revision(0 if expected_rev is None else expected_rev)
        skill_expected = _revision(skill_expected_rev)
        files = [(category, source)]
        line = f"{category} begin {name} {len(source)} {_crc(source)}"
        if expected_rev is not None or skill is not None:
            line += f" {expected}"
        if skill is not None:
            if category != "script":
                raise ValueError("only scripts can have paired manifests")
            _source("skill", name, skill)
            files.append(("skill", skill))
            line += f" skill {len(skill)} {_crc(skill)} {skill_expected}"
        elif skill_expected != "0":
            raise ValueError("missing skill manifest")

        # The catalog revision fences out a pre-existing identical file when
        # the device rejects create-only but that rejection is lost in transit.
        before = self.list_page(category).get("rev")
        legacy = before is None and expected_rev is None and skill is None
        if before is None and not legacy:
            raise DeviceError("revision_required")

        def transfer(command, end):
            try:
                offset = self._command(command).get("offset")
            except (UnknownResult, TimeoutError):
                self._unconfirmed("upload", [key for key, _ in files], name)
            self._check(_uint(offset) and offset == end)

        transfer(line, 0)
        for kind_name, body in files:
            for start in range(0, len(body), CHUNK):
                chunk = body[start:start + CHUNK]
                transfer(f"{kind_name} data {start} {chunk.hex()}", start + len(chunk))
        try:
            result = self._command(f"{category} commit")
        except (UnknownResult, TimeoutError):
            fence = None if legacy else max(int(before), int(expected), int(skill_expected))
            return self._recover_commit(files, name, fence)
        if legacy and set(result) == {"name", "source_bytes"}:
            self._check(result["name"] == name and _uint(result["source_bytes"])
                        and result["source_bytes"] == len(source))
            return result
        self._entry(category, result, name)
        self._check(result["source_bytes"] == len(source) and result["crc32"].lower() == _crc(source)
                    and int(result["rev"]) > max(int(before or 0), int(expected), int(skill_expected)))
        return result

    def delete(self, category, name, expected_rev, skill_rev=None):
        _file(category, name)
        expected = _revision(expected_rev, zero=False)
        line = f"{category} delete {name} {expected}"
        if skill_rev is not None:
            if category != "script":
                raise ValueError("only scripts can have paired manifests")
            skill_rev = _revision(skill_rev, zero=False)
            line += f" {skill_rev}"
        if self.broken:
            raise UnknownResult("reconnect before deleting")
        if self.code is None:
            self.device_info()
        try:
            result = self._command(line)
        except (UnknownResult, TimeoutError):
            self._unconfirmed("delete", (category, "skill") if skill_rev is not None else (category,), name)
        self._check(result.get("deleted") is True and _decimal(result.get("rev"), zero=False)
                    and int(result["rev"]) > max(int(expected), int(skill_rev or 0)))
        return result

    def instance(self, number, action, script=None):
        if not _uint(number, 4) or not number or action not in ("set", "start", "stop", "get", "status"):
            raise ValueError("invalid instance or action")
        line = f"instance {number} {action}"
        if script is not None:
            if action not in ("set", "start") or not valid_stem(script):
                raise ValueError("invalid script argument")
            line += f" {script}"
        elif action == "set":
            raise ValueError("set requires a script")
        result = self._command(line)
        if action in ("get", "status"):
            self._check(_uint(result.get("slot")) and result["slot"] == number
                        and result.get("state") in ("idle", "queued", "running", "sleeping",
                                                   "wait_kv", "done", "stopped", "failed")
                        and _decimal(result.get("slices")) and _uint(result.get("peak_bytes"))
                        and isinstance(result.get("last_error"), str)
                        and all(result.get(k) == "" or valid_stem(result.get(k))
                                for k in ("configured_script", "running_script")))
        elif action == "stop":
            self._check(type(result.get("requested")) is bool)
        else:
            self._check(result.get("configured" if action == "set" else "accepted") is True)
        return result

    def all(self, action):
        if action == "kill-all":
            action = "stop"
        if action not in ("stop", "arm", "status"):
            raise ValueError("invalid all action")
        result = self._command(f"all {action}")
        self._check(type(result.get("latched")) is bool and type(result.get("quiescent")) is bool
                    and (action != "stop" or result["latched"]))
        return result

    def _diagnostics(self, op, cursor):
        start = 0 if cursor is None else int(_revision(cursor))
        result = self._command(op if cursor is None else f"{op} {start}")
        events = result.get("events")
        self._check(_decimal(result.get("cursor")) and type(result.get("more")) is bool
                    and _uint(result.get("overflow")) and _uint(result.get("lost"))
                    and result["lost"] == max(0, result["overflow"] - start)
                    and isinstance(events, list) and len(events) <= 16
                    and (events or not result["more"])
                    and int(result["cursor"]) == start + result["lost"] + len(events))
        for i, event in enumerate(events, start + result["lost"] + 1):
            self._check(isinstance(event, dict) and event.get("seq") == str(i)
                        and _uint(event.get("ms"), 0xffffffff) and isinstance(event.get("event"), str)
                        and re.fullmatch("[a-z_]{1,48}", event["event"]))
        for key, fields in (("heap", ("internal_free", "internal_min", "internal_largest",
                                      "psram_free", "psram_min")),
                            ("audio", ("dropped_frames", "stalls", "overflows", "max_gap_ms"))):
            values = result.get(key)
            self._check(isinstance(values, dict) and all(_uint(values.get(k), 0xffffffff) for k in fields))
        return result

    def diag(self, cursor=None):
        return self._diagnostics("diag", cursor)

    def monitor(self, cursor=None):
        return self._diagnostics("monitor", cursor)


def _legacy_list(client):
    return [(flag, name) for cmd, flag in KINDS.items()
            for name in client.list_files(cmd[5:])[LIST_KEYS[cmd[5:]]]]


def serial_command(port, command, stem=None, source=None):
    """Compatibility API for an already-open port with finite read/write timeouts."""
    client = Client(port)
    if command == "list":
        return _legacy_list(client)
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


def _upload_args(parser, category):
    parser.set_defaults(category=category, action="upload")
    parser.add_argument("stem")
    parser.add_argument("file", type=Path)
    parser.add_argument("--expected-rev", "--rev", help="replace only this revision (default create-only)")
    if category == "script":
        parser.add_argument("--skill", type=Path, help="atomic same-name skill manifest")
        parser.add_argument("--skill-expected-rev", "--skill-rev", default="0")


def _fleet_args(commands):
    for category in (*LIST_KEYS, "cap"):
        sub = commands.add_parser(category).add_subparsers(dest="action", required=True)
        listing = sub.add_parser("list", help="all pages, or one page at cursor and revision")
        listing.add_argument("cursor", nargs="?", type=int)
        listing.add_argument("rev", nargs="?")
        if category == "cap":
            continue
        sub.add_parser("info").add_argument("stem")
        read = sub.add_parser("read", help="read all bytes, or one chunk at offset and revision")
        read.add_argument("stem")
        read.add_argument("offset", nargs="?", type=int)
        read.add_argument("rev", nargs="?")
        read.add_argument("--rev", dest="expected_rev")
        read.add_argument("--output", "-o", type=Path, help="create a new file after full CRC verification")
        _upload_args(sub.add_parser("upload", help="begin, send data and commit in one session"), category)
        sub.add_parser("abort")
        delete = sub.add_parser("delete")
        delete.add_argument("stem")
        delete.add_argument("expected_rev")
        if category == "script":
            delete.add_argument("skill_rev", nargs="?")
    instance = commands.add_parser("instance")
    instance.add_argument("number", type=int, choices=range(1, 5))
    instance.add_argument("action", choices=("set", "start", "stop", "get", "status"))
    instance.add_argument("script", nargs="?")
    commands.add_parser("all").add_argument("action", choices=("stop", "arm", "status"))
    commands.add_parser("kill-all")
    commands.add_parser("device.info")
    for op in ("monitor", "diag"):
        commands.add_parser(op).add_argument("cursor", nargs="?")


def _source_file(path, category, stem):
    if kind(path) != "file":
        raise ValueError("expected a regular source file")
    with path.open("rb") as stream:
        source = stream.read(LIMITS[category] + 4).removeprefix(b"\xef\xbb\xbf")
    _source(category, stem, source)
    return source


def _online(client, args):
    category = args.category
    if category == "device.info":
        return client.device_info()
    if category == "instance":
        return client.instance(args.number, args.action, args.script)
    if category in ("all", "kill-all"):
        return client.all("stop" if category == "kill-all" else args.action)
    if category in ("diag", "monitor"):
        return getattr(client, category)(args.cursor)
    if args.action == "list":
        if args.cursor is not None:
            return client.list_page(category, args.cursor, args.rev)
        return client.cap_list() if category == "cap" else client.list_files(category)
    if args.action == "abort":
        return client.abort(category)
    if args.action == "upload":
        return client.upload(category, args.stem, args.source, args.expected_rev,
                             args.skill_source, args.skill_expected_rev)
    if args.action == "info":
        return client.info(category, args.stem)
    if args.action == "delete":
        return client.delete(category, args.stem, args.expected_rev, args.skill_rev)
    if args.offset is not None:
        if args.output or args.expected_rev is not None or args.rev is None:
            raise ValueError("chunk reads require offset and revision only")
        return client.read_chunk(category, args.stem, args.offset, args.rev)
    meta, body = client.download(category, args.stem, args.expected_rev)
    if args.output:
        with args.output.open("xb") as output:
            output.write(body)
        return meta
    return dict(meta, data=body.hex(), offset=0, next=len(body))


def _offline(args):
    if args.device_code is not None:
        raise ValueError("device identity requires USB")
    if args.category not in ("script", "lib", "list"):
        raise ValueError("offline mode supports script/lib list and create only")
    if args.action == "upload":
        if args.expected_rev is not None or args.skill_source is not None or args.skill_expected_rev != "0":
            raise ValueError("revisioned and paired uploads require USB")
        offline_command(args.data_root, "save-" + args.category, args.stem, args.source)
        return {"name": args.stem, "source_bytes": len(args.source)}
    if args.action != "list" or args.cursor is not None:
        raise ValueError("offline mode supports list and create only")
    entries = offline_command(args.data_root, "list")
    if args.category == "list":
        return entries
    flag = KINDS["save-" + args.category]
    result = {LIST_KEYS[args.category]: sorted(n for f, n in entries if f == flag)}
    if args.category == "script":
        result["selected"] = ""
    return result


def _usb(args):
    try:
        import serial
    except ImportError:
        raise ValueError("USB mode requires pyserial") from None
    port = serial.Serial(port=None, baudrate=115200, timeout=min(args.timeout, 0.25),
                         write_timeout=min(args.timeout, 2))
    port.dtr = port.rts = False
    port.port = args.port

    def reopen():
        port.close()
        port.open()
        return port

    with port:
        client = Client(port, timeout=args.timeout, reconnect=reopen, expected_code=args.device_code)
        if args.category == "list":
            return _legacy_list(client)
        return _online(client, args)


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--data-root", type=Path, help="offline DATA directory (contains scripts/)")
    target.add_argument("--port", "--usb", help="physical USB Serial/JTAG port, e.g. COM12")
    parser.add_argument("--timeout", type=float, default=6, help="seconds per exchange")
    parser.add_argument("--device-code", help="require this device.info code before issuing USB commands")
    parser.set_defaults(skill=None, skill_expected_rev="0", skill_rev=None, cursor=None, action="list")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list")
    _fleet_args(commands)
    _fleet_args(commands.add_parser("fleet").add_subparsers(dest="category", required=True))
    for category in LIST_KEYS:
        aliases = ["save-" + category] if category != "skill" else []
        _upload_args(commands.add_parser(category + "-upload", aliases=aliases), category)
    args = parser.parse_args()
    plain = args.command == "list" or args.command in KINDS
    if args.command != "fleet" and args.action != "upload":
        args.category = args.command
    try:
        if not math.isfinite(args.timeout) or args.timeout <= 0:
            raise ValueError("invalid timeout")
        if args.action == "upload":
            args.source = _source_file(args.file, args.category, args.stem)
            args.skill_source = _source_file(args.skill, "skill", args.stem) if args.skill else None
        result = _offline(args) if args.data_root is not None else _usb(args)
        if args.command == "list":
            for flag, name in sorted(result):
                print(flag, name)
        elif plain:
            print("saved", KINDS[args.command], args.stem)
        else:
            print(json.dumps({"ok": True, "result": result}, separators=(",", ":")))
    except (OSError, ValueError, EOFError) as error:
        if plain:
            parser.error(str(error))
        if isinstance(error, DeviceError):
            code, status = str(error), 2
        elif isinstance(error, (UnknownResult, TimeoutError)):
            code, status = "UNKNOWN_RESULT", 3
        else:
            code, status = type(error).__name__, 1
        detail = {"code": code}
        if isinstance(error, UnknownResult) and error.observed is not None:
            detail["observed"] = error.observed
        print(json.dumps({"ok": False, "error": detail}, separators=(",", ":")))
        raise SystemExit(status)


if __name__ == "__main__":
    main()
