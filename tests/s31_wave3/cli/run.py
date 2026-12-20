# SPDX-License-Identifier: Apache-2.0
"""Wave 3 client protocol and CLI fault injection. No serial ports or persistent files."""
import base64
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import types
from unittest.mock import patch
import zlib

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "scripts"))
import s31_lua as api

checks = 0
BASE = 2**53 + 11
HELLO = dict(phase="local", firmware="esp-claw", code="a" * 64)
SOURCE = b"--" + b"a" * 1021 + "中文".encode() + b"\nreturn 42"
SKILL = b'{"name":"demo"}'


def check(condition, label):
    global checks
    if not condition:
        raise AssertionError(label)
    checks += 1


def raises(error, function, *args, code=None, **kwargs):
    try:
        function(*args, **kwargs)
    except error as exc:
        check(code is None or str(exc) == code, (code, exc))
        return
    raise AssertionError((error, function, args))


def metadata(name="demo", body=SOURCE, rev=BASE):
    return dict(name=name, rev=str(rev), source_bytes=len(body), crc32=f"{zlib.crc32(body):08x}")


def page(rows, cursor=0, rev=BASE, category="script"):
    result = dict(items=rows, next=cursor, rev=str(rev))
    result[api.LIST_KEYS[category]] = [r["name"] for r in rows]
    if category == "script":
        result["selected"] = ""
    return result


def diag():
    return dict(cursor="5", more=False, overflow=4, lost=2,
                events=[dict(seq="5", ms=99, event="handshake")],
                heap=dict(internal_free=1, internal_min=2, internal_largest=3, psram_free=4, psram_min=5),
                audio=dict(dropped_frames=6, stalls=7, overflows=8, max_gap_ms=9))


class Link:
    """Peer with scripted replies. Decode real envelopes and retain commands for replay checks."""
    def __init__(self, reply, hello=HELLO):
        self.reply = reply
        self.hello = hello
        self.commands = []
        self.sent = set()

    def send(self, raw):
        request = json.loads(raw)
        rid = request["request_id"]
        assert rid not in self.sent and request["v"] == 1 and len(raw) <= 4096
        self.sent.add(rid)
        if request["method"] == "device.info":
            assert request["params"] == {}
            self.commands.append("device.info")
            result = self.hello
        else:
            assert self.commands and request["method"] == "fleet.command"
            parts = request["params"]["parts"]
            assert all(len(p) == 120 for p in parts[:-1]) and 0 < len(parts[-1]) <= 120
            line = base64.b64decode("".join(parts), validate=True).decode()
            self.commands.append(line)
            result = self.reply(line)
        if isinstance(result, (bytes, Exception)):
            self.response = result
        else:
            frame = dict(v=1, request_id=rid, ok=True, result=result)
            if isinstance(result, str):
                frame = dict(v=1, request_id=rid, ok=False, error={"code": result})
            self.response = json.dumps(frame).encode()

    def recv(self, deadline):
        if isinstance(self.response, Exception):
            raise self.response
        return self.response


class Stream:
    def __init__(self, link, **kwargs):
        self.link = link
        self.input = bytearray()
        self.output = bytearray(b'boot\r\n{"request_id":"old"}\r\n')
        self.zero = True
        self.is_open = True

    def write(self, data):
        if self.zero:
            self.zero = False
            return 0
        n = min(len(data), 13)
        self.input.extend(data[:n])
        if self.input.endswith(b"\n"):
            if not self.input.endswith(b"!\n"):
                self.link.send(bytes(self.input))
                self.output.extend(self.link.recv(None) + b"\r\n")
            self.input.clear()
        return n

    def read(self, size):
        data = bytes(self.output[:min(size, 7)])
        del self.output[:len(data)]
        return data

    def close(self):
        self.is_open = False

    def open(self):
        self.is_open = True

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


def body_reply(line, rev=BASE, body=SOURCE):
    category, op, name, *args = line.split()
    if category == "skill":
        body = SKILL
    item = metadata(name, body, rev)
    if op == "read":
        pos = int(args[0])
        assert args[1] == str(rev)
        data = body[pos:pos + 1024]
        item.update(offset=pos, data=data.hex(), next=pos + len(data))
    else:
        assert op == "info"
    return item


def peer(line):
    category, op, *args = line.split()
    if category == "cap":
        pos = int(args[0]) if args else 0
        return dict(capabilities=[dict(name=("kv.get" if pos else "sleep"), mode="fleet", requires=1)],
                    next=0 if pos else 1, rev="73")
    if op == "list":
        if args:
            assert args == ["12", str(BASE)]
            return page([metadata(body=SKILL if category == "skill" else SOURCE)], category=category)
        return page([metadata("x" + str(i), b"x") for i in range(12)], 12, category=category)
    if op in ("read", "info"):
        return body_reply(line)
    if op == "begin":
        return {"offset": 0}
    if op == "data":
        return {"offset": int(args[0]) + len(bytes.fromhex(args[1]))}
    if op == "commit":
        return metadata(body=SKILL if category == "skill" else SOURCE, rev=BASE+1)
    if op == "delete":
        return dict(deleted=True, rev=str(BASE+1))
    if op == "abort":
        return dict(aborted=True)
    if category == "instance":
        if args[0] in ("get", "status"):
            return dict(slot=int(op), state="idle", slices="0", peak_bytes=123,
                        configured_script="demo", running_script="", last_error="")
        return {{"set": "configured", "start": "accepted", "stop": "requested"}[args[0]]: True}
    if category == "all":
        return dict(latched=op == "stop", quiescent=False)
    if category in ("diag", "monitor"):
        return diag()
    raise AssertionError(line)


def protocol():
    link = Link(peer)
    client = api.Client(Stream(link))
    for kind in ("script", "lib", "skill"):
        listing = client.list_files(kind)
        check(len(listing["items"]) == 13 and listing["next"] == 0
              and listing[api.LIST_KEYS[kind]][-1] == "demo", kind)
        body = SKILL if kind == "skill" else SOURCE
        check(client.read(kind, "demo", str(BASE)) == body, kind)
        check(client.read_chunk(kind, "demo", len(body), BASE)["data"] == "", "EOF")
        check(client.upload(kind, "demo", body, BASE) == metadata(body=body, rev=BASE+1), kind)
        check(client.abort(kind)["aborted"], "abort")
        check(client.delete(kind, "demo", BASE)["deleted"], "delete")
    client.upload("script", "demo", SOURCE, BASE, SKILL, "0")
    check(link.commands[-5:] == [
        f"script begin demo {len(SOURCE)} {metadata()['crc32']} {BASE} skill {len(SKILL)} "
        f"{metadata(body=SKILL)['crc32']} 0",
        "script data 0 " + SOURCE[:1024].hex(), "script data 1024 " + SOURCE[1024:].hex(),
        "skill data 0 " + SKILL.hex(), "script commit"], "paired order")
    client.delete("script", "demo", BASE, BASE)
    check(link.commands[-1] == f"script delete demo {BASE} {BASE}", "paired delete")
    check(len(client.cap_list()["capabilities"]) == 2, "cap paging")
    for op in ("get", "status", "set", "start", "stop"):
        check(client.instance(4, op, "demo" if op in ("set", "start") else None), op)
    check(client.instance(1, "start")["accepted"], "default script")
    for op in ("kill-all", "stop", "arm", "status"):
        check(not client.all(op)["quiescent"], op)
    check(client.diag("2") == client.monitor(2) == diag(), "diagnostic gaps")
    check(link.commands.count("device.info") == 1, "one handshake")
    raises(api.DeviceError, client.read, "script", "demo", "1", code="rev_conflict")
    before = len(link.commands)
    for rev in (True, -1, 1.0, "01", "+1", "", str(2**64), "१", "1\n", "0"):
        raises(ValueError, client.delete, "script", "demo", rev)
    for bad in ("aux", "com1", "a b", "a\n", "../demo", "", "x" * 33):
        raises(ValueError, client.info, "script", bad)
    for size in (0, 1025):
        raises(ValueError, client.upload, "skill", "demo", b"x" * size)
    for arg in (0, True, 5, "1"):
        raises(ValueError, client.instance, arg, "get")
    raises(ValueError, client.upload, "lib", "demo", SOURCE, BASE, SKILL)
    raises(ValueError, client.read_chunk, "script", "demo", False, BASE)
    raises(ValueError, client.instance, 1, "stop", "demo")
    raises(ValueError, client.instance, 1, "set")
    check(len(link.commands) == before, "invalid inputs blocked locally")


def faults():
    for response, code in [("BUSY", "BUSY"), ({"error": "library_in_use"}, "library_in_use"),
                           ({"error": "paired_revision_required"}, "paired_revision_required"),
                           ({"error": "not_found"}, "not_found")]:
        raises(api.DeviceError, api.Client(Link(lambda _: response)).info, "script", "demo", code=code)
    for value in (False, True, -1, 0, float("nan"), float("inf")):
        raises(ValueError, api.Client, Link(peer), value)
    raises(ValueError, api.Client, Link(peer), expected_code="a"*63)
    link = Link(peer)
    raises(api.UnknownResult, api.Client(link, expected_code="b"*64).all, "arm")
    check(link.commands == ["device.info"], "initial pin blocks all mutations")
    for bad in (b'{"v":1,"v":1}', b"x" * 8193, b"\xff", b'{"v":NaN}', b'{"ok":1e99}',
                {"error": False}, EOFError(), OSError()):
        client = api.Client(Link(lambda _: bad))
        raises(api.UnknownResult, client.info, "script", "demo")
        raises(api.UnknownResult, client.info, "script", "demo")
    for key, value in (("code", "F"*64), ("code", "0"*63), ("firmware", "peer"), ("phase", "remote")):
        link = Link(peer, dict(HELLO, **{key: value}))
        raises(api.UnknownResult, api.Client(link).all, "arm")
        check(link.commands == ["device.info"], "wrong device")
    for key, value in (("source_bytes", True), ("source_bytes", 12289), ("rev", 1),
                       ("rev", "0"), ("rev", "18446744073709551616"), ("name", "other"),
                       ("crc32", 0), ("crc32", "a"*7), ("crc32", "1234567z")):
        bad = dict(metadata(), **{key: value})
        raises(api.UnknownResult, api.Client(Link(lambda _: bad)).info, "script", "demo")
    for key, value in (("offset", False), ("offset", 1), ("next", True), ("next", 0), ("next", 1025),
                       ("rev", str(BASE+1)), ("data", "ff"*1025), ("data", "ab "*10), ("data", "A0"*1024),
                       ("data", "0"), ("data", "ff"*1024), ("source_bytes", 1031), ("crc32", "00000000")):
        def corrupt(line):
            result = body_reply(line)
            if " read " in line:
                result[key] = value
            return result
        raises(api.UnknownResult, api.Client(Link(corrupt)).read, "script", "demo")
    for bad in (page([metadata()] * 13), page([metadata()], True), page([metadata()], 2), page([], 1),
                page([metadata()], rev=1), dict(page([metadata()]), scripts=[]), dict(page([]), rev=5),
                dict(page([]), selected="wrong"), dict(page([]), items=None)):
        raises(api.UnknownResult, api.Client(Link(lambda _: bad)).list_files, "script")
    for second in (page([metadata("DEMO")]), page([metadata("foo")], rev=BASE+1), page([metadata("foo")], 1)):
        reply = iter([page([metadata()], 1), second])
        raises(api.UnknownResult, api.Client(Link(lambda _: next(reply))).list_files, "script")
    for key, value in (("lost", True), ("more", 0), ("overflow", -1), ("cursor", "4"),
                       ("events", []), ("heap", {}), ("audio", [])):
        bad = dict(diag(), **{key: value})
        raises(api.UnknownResult, api.Client(Link(lambda _: bad)).diag, 2)
    for op, bad in (("begin", {"offset": False}), ("data", {"offset": 1025}),
                    ("commit", metadata()), ("commit", dict(metadata(rev=BASE+1), crc32="00000000")),
                    ("commit", {"name": "demo", "source_bytes": len(SOURCE)})):
        link = Link(lambda line: bad if line.split()[1] == op else peer(line))
        raises(api.UnknownResult, api.Client(link).upload, "script", "demo", SOURCE)
        check(link.commands[-1].split()[1] == op, "invalid ACK")
    for bad in (dict(deleted=1, rev=str(BASE+1)), dict(deleted=True, rev=str(BASE))):
        raises(api.UnknownResult, api.Client(Link(lambda _: bad)).delete, "lib", "demo", BASE)
    for bad in (True, None, -1, 123456):
        stream = Stream(Link(peer))
        stream.write = lambda data: bad
        raises(api.UnknownResult, api.Client(stream).device_info)
    stream = Stream(Link(peer))
    stream.write = lambda data: 0
    raises(TimeoutError, api.Client(stream, timeout=0.01).device_info)
    stream = Stream(Link(peer))
    stream.read = lambda size: b""
    raises(TimeoutError, api.Client(stream, timeout=0.01).device_info)
    stream = Stream(Link(peer))
    real = stream.write
    stream.write = lambda data: real(data) if not stream.input else -1
    client = api.Client(stream)
    raises(api.UnknownResult, client.device_info)
    stream.write = real
    check(client.reconnect() == HELLO and not stream.input, "partial write resynchronization")
    link = Link(lambda _: "HANDSHAKE_REQUIRED")
    client = api.Client(link)
    raises(api.DeviceError, client.all, "arm", code="HANDSHAKE_REQUIRED")
    check(client.reconnect(Link(peer)) == HELLO, "fresh handshake")
    raises(api.UnknownResult, client.reconnect, Link(peer, dict(HELLO, code="b"*64)))
    raises(api.UnknownResult, client.all, "arm")


def serial_resync():
    # Closing a PC handle need not disconnect USB. The MCU still has a valid
    # mutation in RX, missing only its terminator. A bare LF would execute it.
    old = json.dumps(dict(v=1, request_id="previous", method="fleet.command",
                          params={"parts": [base64.b64encode(b"all arm").decode()]})).encode()

    class Handle(Stream):
        def write(self, data):
            # Split the invalidator itself across writes.
            n = min(1 if len(data) <= 2 else 13, len(data))
            wire.extend(data[:n])
            pending.extend(data[:n])
            if not pending.endswith(b"\n"):
                return n
            line = bytes(pending[:-1])
            pending.clear()
            if line == old:
                executed.append(line)
            try:
                request = json.loads(line)
            except ValueError:
                # Some transports discard this error when hello changes session.
                if reject:
                    self.output.extend(b'{"v":1,"request_id":null,"ok":false,"error":{"code":"INVALID_JSON"}}\n')
            else:
                if request["method"] == "device.info":
                    self.link.send(line)
                    self.output.extend(self.link.recv(None) + b"\n")
            return n

    for mode in ("first", "same", "replacement", "callback"):
        for reject in (False, True):
            wire, pending, executed = bytearray(), bytearray(), []
            first, replacement = Handle(Link(peer)), Handle(Link(peer))
            client = api.Client(first, timeout=0.1, reconnect=lambda: replacement)
            if mode != "first":
                client.device_info()
                wire.clear()
            target = first if mode in ("first", "same") else replacement
            pending.extend(old)
            if reject:
                target.output.extend(b'{"request_id":"old","cut":')
            else:
                # Firmware can prepend LF after a previous short TX, and
                # discard the invalidator's error as hello replaces the session.
                target.output.extend(b'{"v":1,"cut":"\xff\n')
            info = (client.device_info() if mode == "first" else
                    client.reconnect() if mode == "callback" else client.reconnect(target))
            check(info == HELLO and wire.startswith(b"!\n{") and not pending and not executed,
                  ("serial stale mutation", mode, reject))

    # A delayed valid hello from the old session never substitutes for a
    # missing or malformed current response, even when the device code matches.
    stale = json.dumps(dict(v=1, request_id="old", ok=True, result=HELLO)).encode() + b"\n"
    for malformed in (False, True):
        stream = Stream(Link(peer))
        stream.output.extend(stale)
        stream.link.recv = lambda _: stream.link.response[:-1] if malformed else b""
        client = api.Client(stream, timeout=0.05)
        raises(api.UnknownResult if malformed else TimeoutError, client.all, "arm")
        check(stream.link.commands == ["device.info"] and client.broken, "failed hello blocks mutation")

    # Losing the write after the poison byte must not let hello or a mutation
    # follow in the same exchange. Reconnect sends another full invalidator.
    wire, pending, executed = bytearray(), bytearray(old), []
    stream = Handle(Link(peer))
    send = stream.write
    stream.write = lambda data: -1 if wire else send(data)
    client = api.Client(stream)
    raises(api.UnknownResult, client.all, "arm")
    check(wire == b"!" and not executed, "interrupted invalidator")
    stream.write = send
    check(client.reconnect(stream) == HELLO and wire.startswith(b"!!\n{") and not executed,
          "complete invalidator on retry")


def lost_ack():
    for operation in ("begin", "data", "delete"):
        first = Link(lambda line: TimeoutError() if line.split()[1] == operation else peer(line))
        second = Link(peer)
        client = api.Client(first, reconnect=lambda: second)
        try:
            if operation == "delete":
                client.delete("script", "demo", BASE)
            else:
                client.upload("script", "demo", SOURCE, BASE)
        except api.UnknownResult as error:
            check(error.observed == {"script": {k: metadata()[k] for k in ("rev", "source_bytes", "crc32")}},
                  "verified existing content on missing " + operation)
        else:
            raise AssertionError(operation)
        check(first.commands[-1].split()[1] == operation and second.commands == [
            "device.info", "script info demo", f"script read demo 0 {BASE}", f"script read demo 1024 {BASE}"
        ], "inspection only after missing " + operation)
    for fault in ("timeout", "disconnect", "wrong_device", "stale", "changed", "split", "corrupt", "missing"):
        def commit(line):
            if line.endswith(" commit"):
                return TimeoutError() if fault == "timeout" else EOFError()
            return peer(line)

        def inspect(line):
            if fault == "missing":
                return {"error": "not_found"}
            rev = BASE if fault == "stale" else BASE+1
            if fault == "split" and line.startswith("skill "):
                rev += 1
            result = body_reply(line, rev, b"x" if fault == "changed" else SOURCE)
            if fault == "corrupt" and " read " in line:
                result["data"] = "00" + result["data"][2:]
            return result

        first = Link(commit)
        second = Link(inspect, dict(HELLO, code="b"*64) if fault == "wrong_device" else HELLO)
        client = api.Client(first, reconnect=lambda: second)
        args = ("script", "demo", SOURCE, BASE, SKILL, "0")
        if fault in ("timeout", "disconnect"):
            result = client.upload(*args)
            check(result["reconciled"] and result["rev"] == str(BASE+1), fault)
            check(second.commands[-1] == f"skill read demo 0 {BASE+1}", "paired readback")
        else:
            raises(api.UnknownResult, client.upload, *args)
        check(first.commands.count("script commit") == 1 and second.commands[0] == "device.info"
              and all(cmd.split()[1] in ("info", "read") for cmd in second.commands[1:]), "no replay")
        if fault == "wrong_device":
            check(len(second.commands) == 1, "identity mismatch before read")
    first = Link(lambda _: TimeoutError())
    second = Link(lambda _: {"error": "not_found"})
    client = api.Client(first, reconnect=lambda: second)
    raises(api.UnknownResult, client.delete, "script", "demo", BASE, BASE)
    check(second.commands == ["device.info", "script info demo", "skill info demo"], "lost delete ACK")


def command_line(tmp):
    def cli(*args, status=0, handler=peer):
        link = Link(handler)
        serial = types.SimpleNamespace(Serial=lambda **kwargs: Stream(link))
        output = io.StringIO()
        with patch.dict(sys.modules, serial=serial), patch.object(sys, "argv", ["cli", "--usb", "mock", *args]):
            with contextlib.redirect_stdout(output):
                if status:
                    raises(SystemExit, api.main, code=str(status))
                else:
                    api.main()
        payload = json.loads(output.getvalue())
        check(payload["ok"] is (status == 0), args)
        return payload.get("result", payload.get("error"))

    script = tmp / "demo.lua"
    script.write_bytes(SOURCE)
    skill = tmp / "demo.json"
    skill.write_bytes(SKILL)
    output = tmp / "copy.lua"
    cli("script", "upload", "demo", str(script), "--expected-rev", str(BASE), "--skill", str(skill))
    cli("skill-upload", "demo", str(skill))
    cli("fleet", "script", "list")
    cli("lib", "info", "demo")
    cli("script", "read", "demo", "--rev", str(BASE), "-o", str(output))
    check(output.read_bytes() == SOURCE, "verified CLI download")
    cli("script", "read", "demo", "-o", str(output), status=1)
    cli("skill", "read", "demo", "0", str(BASE))
    cli("script", "delete", "demo", str(BASE), str(BASE))
    cli("lib", "abort")
    cli("instance", "1", "set", "demo")
    cli("fleet", "instance", "1", "start")
    cli("kill-all")
    cli("all", "status")
    cli("cap", "list")
    cli("diag", "2")
    cli("monitor", "2")
    cli("device.info")
    cli("--device-code", HELLO["code"], "all", "arm")
    cli("--device-code", "b"*64, "all", "arm", status=3)
    error = cli("lib", "info", "demo", status=2, handler=lambda _: {"error": "not_found"})
    check(error["code"] == "not_found", "CLI device error")
    error = cli("lib", "info", "demo", status=3, handler=lambda _: EOFError())
    check(error["code"] == "UNKNOWN_RESULT", "CLI uncertain result")


if __name__ == "__main__":
    protocol()
    faults()
    serial_resync()
    lost_ack()
    with tempfile.TemporaryDirectory(prefix="wave3-cli-") as directory:
        command_line(Path(directory))
    print(f"cli3: {checks}/{checks} checks PASS")
