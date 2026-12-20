# SPDX-License-Identifier: Apache-2.0
"""An SDK byte stream over the native Host executable, with separate test controls."""
import base64
import hashlib
import json
from queue import Empty, Queue
import shutil
import subprocess
from threading import Thread

from s31_lua import Client, DeviceError


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class ByteStream:
    def __init__(self, rig):
        self.rig = rig
        self.session = rig.session
        self.pending = bytearray()
        self.rx = bytearray()
        self.lost = False

    def write(self, data):
        if self.session != self.rig.session:
            raise EOFError("disconnected")
        chunk = data[:137]
        self.pending.extend(chunk)
        if self.pending.endswith(b"\n"):
            frame = bytes(self.pending)
            self.pending.clear()
            reply = self.rig.exchange(b">" + frame)
            if self.rig.should_drop(frame, reply):
                self.lost = True
            else:
                self.rx.extend(reply)
        return len(chunk)

    def read(self, size):
        if self.session != self.rig.session:
            raise EOFError("disconnected")
        if self.lost:
            self.lost = False
            raise TimeoutError("injected ACK loss")
        chunk = self.rx[:min(size, 127)]
        del self.rx[:len(chunk)]
        return bytes(chunk)


def _reader(pipe, queue):
    try:
        for line in pipe:
            queue.put(line)
    finally:
        queue.put(b"")


class Rig:
    def __init__(self, tmp, exe, env):
        self.tmp, self.exe, self.env = tmp, exe, env
        self.proc = None
        self.session = self.compile_stops = self.dropped = 0
        self.drop = None
        self.checks, self.rounds, self.boots, self.faults = [], [], [], []

    def check(self, condition, label):
        self.checks.append({"name": label, "ok": bool(condition)})
        if not condition:
            raise AssertionError(label)

    def boot(self, fault=None):
        before = digest(self.tmp / "case.bin")
        self.proc = subprocess.Popen([self.exe], cwd=self.tmp, env=self.env,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.lines = Queue()
        self.reader = Thread(target=_reader, args=(self.proc.stdout, self.lines), daemon=True)
        self.reader.start()
        header, counters = self._response().splitlines()
        fields = header.split()
        count, opens, migrated, ready, volume = map(int, fields[:-1])
        stats = json.loads(counters)
        stats.update(legacy_opens=opens, qrp1=bool(migrated) if ready else None)
        self.record = dict(before=before, skills=count, startup=stats, ready=bool(ready),
                           volume_ready=bool(volume), reason=fields[-1].decode("ascii"))
        if fault:
            self.record["name"] = fault
            self.faults.append(self.record)
        else:
            self.boots.append(self.record)
            index = len(self.boots)
            self.check(ready and volume and count > 0, f"boot {index} loaded a nonempty DATA registry")
            self.check(migrated and opens == int(index == 1), f"boot {index} QRP1 migration once only")
        self.session += 1
        self.client = Client(ByteStream(self), reconnect=self._reopen)
        return self.client

    def close(self):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait(timeout=5)
        self.reader.join(timeout=5)
        self.proc.stdout.close()
        self.proc.stdin.close()
        self.proc = None

    def shutdown(self):
        stats = json.loads(self.exchange(b"Q\n"))
        if self.proc.wait(timeout=5):
            raise RuntimeError("native bridge failed during shutdown")
        self.close()
        self.record.update(stats, after=digest(self.tmp / "after.bin"))

    def reboot(self):
        self.shutdown()
        shutil.copyfile(self.tmp / "after.bin", self.tmp / "case.bin")
        return self.boot()

    def _reopen(self):
        self.exchange(b"D\n")
        self.session += 1
        return ByteStream(self)

    def reconnect(self):
        self.client = Client(self._reopen(), reconnect=self._reopen)
        return self.client

    def exchange(self, request):
        if request.count(b"\n") != 1 or not request.endswith(b"\n"):
            raise ValueError("expected one LF-terminated frame")
        self.proc.stdin.write(request)
        self.proc.stdin.flush()
        return self._response()

    def _response(self):
        reply = bytearray()
        while True:
            try:
                line = self.lines.get(timeout=15)
            except Empty as exc:
                raise RuntimeError("native bridge stalled") from exc
            if not line:
                raise RuntimeError(f"native bridge exited with {self.proc.wait(timeout=5)}")
            if line == b"!end\n":
                return bytes(reply)
            if line == b"!compile\n":
                # Same authorized USB session. A new hello would discard
                # the current upload and invalidate this cancellation test.
                urgent = Client(ByteStream(self))
                urgent.code = self.client.code
                stop = urgent.all("stop")
                self.check(stop["latched"] and not stop["quiescent"], "STOP ACK before compiler retired")
                self.compile_stops += 1
            else:
                reply.extend(line)

    def drop_ack(self, prefix=""):
        if self.drop is not None:
            raise RuntimeError("ACK loss already armed")
        self.drop = prefix.encode()

    def should_drop(self, frame, reply):
        if self.drop is None:
            return False
        request = json.loads(frame)
        parts = request["params"].get("parts", [])
        if not base64.b64decode("".join(parts), validate=True).startswith(self.drop):
            return False
        # Consume an actual on-wire reply. Never manufacture an ACK for
        # a missing or misrouted response.
        if json.loads(reply)["request_id"] != request["request_id"]:
            raise AssertionError("incorrect ACK selected for loss")
        self.drop = None
        self.dropped += 1
        return True

    def stop_on_compile(self):
        self.exchange(b"K\n")

    def _views(self, opcode):
        views = {}
        for line in self.exchange(opcode).decode("ascii").splitlines():
            name, live, source, *libs = line.split()
            views[name] = {"live": bool(int(live)), "source": bytes.fromhex(source),
                           "libraries": [bytes.fromhex(data) for data in libs]}
        return views

    def wake(self):
        return self._views(b"W\n")

    def snapshot(self):
        return self._views(b"S\n")

    def invoke(self, name, args=None):
        raw = json.dumps({} if args is None else args, separators=(",", ":"), allow_nan=False)
        result = json.loads(self.exchange(f"Iskill_{name} {raw}\n".encode()))
        if not result["ok"]:
            raise DeviceError(result["error"])
        return result["result"]
