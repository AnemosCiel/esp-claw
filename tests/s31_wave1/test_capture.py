"""Offline protocol replay. No pyserial, hardware, firmware image or user log required."""
import hashlib
import io
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
import wave1_capture as capture


READY = "W1 READY mode=suspend jedec=464018 nonce=abc123ef blank=1"
DONE = "W1 DONE audio=1 bdl=1 lua=1 kill=1 ok=1"
KILL = "W1 KILL board_us=200000 closed=5 queued=0 timers=0 ok=1"


def fixture(variant="suspend"):
    lines = [
        READY.replace("suspend", variant),
        "W1 LUA abi=5.5.1 int=4 num=4",
        "W1 LUA case=comment bytes=12288 peak=16000 us=2500 result=accept quota=0 live=0 ok=1",
        "W1 LUA case=compute bytes=12288 peak=98304 us=25000 result=accept quota=0 live=0 ok=1",
        "W1 LUA case=globals bytes=12288 peak=131000 us=22000 result=compile_memory quota=1 live=0 ok=1",
        "W1 LUA case=over bytes=12289 peak=0 us=0 result=entry_too_large quota=0 live=0 ok=1",
        "W1 KILL_READY", KILL,
        "W1 AUDIO_CFG rate=16000 frames=256 desc=6 queue=5 ref_ms=80 tx_lag_blk=6 "
        "ref_lag_blk=5 pa=0 stack=psram",
        "W1 MSPI mhz=80 pes=75 per=7a rd=35 mask=80 delay_s=32 delay_r=32 unit_s=128 "
        "unit_r=128 enabled=1 checks=1 raw0=3 raw1=3 ticks=500 gap_us=1100 sus_seen=0 ok=1",
        ("W1 PROOF erase_pairs=1 prog_pairs=0 clear_bad=0 xip_text=0 xip_ro=0 ok=1"
         if variant == "suspend" else
         "W1 PROOF erase_pairs=0 prog_pairs=0 clear_bad=0 xip_text=1 xip_ro=1 ok=1"),
        "W1 FLASH sectors=64 pages=1024 erase_us=25000 prog_us=100 span_us=2000000 ok=1",
    ]
    for phase in ("baseline", "flash", "bdl"):
        lines.append(f"W1 AUDIO phase={phase} dt_us=2500000 tx_blk=156 rx_blk=156 tx_eof=156 "
                     "rx_eof=156 tx_gap_us=16900 rx_gap_us=32000 tx_isr_us=16000 rx_isr_us=16100 "
                     "tx_free_ms=48 rx_free_ms=64 tx_ovf=0 rx_ovf=0 tx_zero=0 tx_bad=0 ref_bad=0 "
                     "io_bad=0 desc_bad=0 ref_blk=156 dma_blk=156 skew_blk=1 int_min=120000 "
                     "ps_min=3000000 ok=1")
    for case in "blank config state_a state_b both version first_io fat_io unmount mutators".split():
        prefix = "W1 bdl case=" + case
        rc = {"config": "109", "unmount": "103"}.get(case, "10d")
        blocked = 6 if case == "mutators" else 1
        lines.extend([prefix + " before=" + "a1" * 32, prefix + " after=" + "a1" * 32,
                      prefix + " stage=fat_mount cleanup=0 release_blocked=1 injected="
                      + str(int(case.endswith("_io"))),
                      prefix + f" rc={rc} blocked={blocked} writes=0 erases=0 pass=1"])
    lines.extend(["W1 bdl stage=legacy_build rc=0 close=0", "W1 bdl stage=fresh_raw_release rc=0"])
    for volume in ("legacy", "fresh"):
        lines.extend([
            f"W1 bdl vol={volume} stage=write rc=0 close=0 blocked=0 release_e=1",
            f"W1 bdl vol={volume} remount=verify_changed rc=0 close=0 blocked=1 release_blocked=1",
            f"W1 bdl volume={volume} pass=1",
        ])
    for path, erases in [("wl", 0), ("bdl", 1)]:
        lines.extend(f"W1 sync path={path} i={i} us={i} e={erases} file_us={i+1} fe=2"
                     for i in range(32))
        lines.append(f"W1 sync_summary path={path} n=32 e={erases*32} max_us=31 fe=64 file_max_us=32")
    return lines + ["W1 bdl result=PASS rc=0 erases=200 writes=300 violations=0",
                    "W1 SCRATCH ok=1", DONE]


class FakePort:
    def __init__(self, lines, delay=1000000000):
        self.data = bytearray(("\r\n".join(lines) + "\r\n").encode("ascii"))
        self.frames = []
        self.now = 0
        self.delay = delay

    def reset_input_buffer(self):
        pass

    @property
    def in_waiting(self):
        return min(13, len(self.data))

    def read(self, n):
        if not self.data:
            self.now += 1_000_000_000
        chunk = self.data[:n]
        del self.data[:n]
        return bytes(chunk)

    def write(self, frame):
        self.frames.append(frame)
        if frame == b"kill-all\n":
            self.now += self.delay
        return len(frame)

    def run(self, variant="suspend"):
        return capture.receive(self, variant, lambda: self.now)


class CaptureTests(unittest.TestCase):
    def test_complete_fragmented_replay(self):
        for variant in ("suspend", "xip"):
            port = FakePort(fixture(variant))
            report = port.run(variant)
            self.assertTrue(report["ok"], report["failures"])
            self.assertEqual(report["host_us"], 1000000)
            self.assertEqual(port.frames, [b"W1 HELLO\n", b"W1 RUN abc123ef\n", b"kill-all\n"])
            self.assertEqual(report["sync"]["bdl"]["us"], {"p50": 15, "p95": 30, "max": 31})
            self.assertNotIn("abc123ef", json.dumps(report))

    def test_unknown_and_oversize_not_retained(self):
        lines = fixture()
        lines[1:1] = ["private", "W1 private", "W1 bdl case=private before=" + "a" * 64,
                      "W1 KILL_READY token=private", "private" * 200 + DONE]
        report = FakePort(lines).run()
        self.assertTrue(report["ok"])
        self.assertNotIn("private", json.dumps(report))
        for line in [b"W1 KILL_READY\x00", b"W1 AUDIO_START rc=123456789", b"W1 PREFLIGHT ok=2",
                     b"W1 DONE audio=1 bdl=1 lua=1 kill=1 ok=4294967296", b"W1 \xff"]:
            self.assertIsNone(capture.parse(line))

    def test_preflight_and_replay_never_authorize_twice(self):
        for bad in [READY.replace("suspend", "xip"), READY.replace("464018", "464019"),
                    READY.replace("blank=1", "blank=0"), READY + " extra=1", "W1 PREFLIGHT ok=0",
                    READY.replace("abc123ef", "ABC123EF"), "W1 KILL_READY"]:
            port = FakePort([bad, READY])
            self.assertFalse(port.run()["ok"])
            self.assertEqual(port.frames, [b"W1 HELLO\n"])
        for lines in [[READY, READY], [READY, "W1 KILL_READY", "W1 KILL_READY"]]:
            port = FakePort(lines)
            self.assertFalse(port.run()["ok"])
            self.assertEqual(port.frames.count(b"W1 RUN abc123ef\n"), 1)
            self.assertLessEqual(port.frames.count(b"kill-all\n"), 1)

    def test_failures_independent_of_done(self):
        for old, new, failed in [
            ("after=a1", "after=11", "bdl.blank"),
            ("writes=0", "writes=1", "bdl.blank"),
            ("rx_gap_us=32000", "rx_gap_us=32001", "audio.baseline"),
            ("ref_bad=0", "ref_bad=1", "audio.baseline"),
            ("peak=98304", "peak=98305", "lua.compute"),
            ("board_us=200000", "board_us=200001", "kill.board"),
            ("erase_pairs=1", "erase_pairs=0", "proof"),
            ("clear_bad=0", "clear_bad=1", "proof"),
            ("delay_s=32", "delay_s=31", "mspi"),
            ("pages=1024", "pages=1023", "flash"),
            ("path=bdl i=3 ", "path=bdl i=2 ", "sync.bdl"),
            ("n=32 e=0", "n=32 e=2", "sync.wl"),
            ("remount=verify_changed", "remount=headers", "bdl.legacy"),
        ]:
            with self.subTest(failed=failed, new=new):
                lines = "\n".join(fixture()).replace(old, new, 1).splitlines()
                self.assertEqual(FakePort(lines).run()["failures"], [failed])
        lines = "\n".join(fixture("xip")).replace("xip_ro=1", "xip_ro=0").splitlines()
        self.assertEqual(FakePort(lines).run("xip")["failures"], ["proof"])

    def test_kill_host_includes_board_time(self):
        for board_us, elapsed_ns, expected in [
            (1161, 0, False), (0, 0, False), (1161, 1160000, False),
            (1161, 1161000, True), (1161, 1900000, True),
            (1161, 1000000000, True), (1161, 1000000001, False),
        ]:
            with self.subTest(board_us=board_us, elapsed_ns=elapsed_ns):
                lines = [line.replace("board_us=200000", f"board_us={board_us}") for line in fixture()]
                report = FakePort(lines, elapsed_ns).run()
                self.assertTrue(report["checks"]["kill.board"])
                self.assertEqual(report["failures"], [] if expected else ["kill.host"])
                self.assertEqual(report["ok"], expected)

    def test_scratch_requires_one_success_before_done(self):
        prefix = fixture()[:-2]
        success = "W1 SCRATCH ok=1"
        self.assertTrue(FakePort(prefix + [success, DONE]).run()["checks"]["scratch"])
        for frames in ([], ["W1 SCRATCH ok=0"], ["W1 SCRATCH ok=2"],
                       [success, success], ["W1 SCRATCH ok=0", success], [DONE, success]):
            with self.subTest(frames=frames):
                report = FakePort(prefix + frames + [DONE]).run()
                self.assertFalse(report["ok"])
                self.assertEqual(report["failures"], ["scratch"])

    def test_partial_results_and_timeout(self):
        report = FakePort(fixture()[:8] + ["W1 AUDIO_START rc=103", DONE]).run()
        self.assertTrue(report["checks"]["kill.board"])
        self.assertFalse(report["checks"]["audio.config"])
        self.assertEqual(report["records"][-2], {"kind": "AUDIO_START", "rc": 0x103})
        report = FakePort(fixture()[:-1]).run()
        self.assertEqual(report["error"], "timeout")
        self.assertTrue(report["checks"]["sync.wl"])
        self.assertFalse(report["ok"])

    def test_read_only_early_rejection(self):
        for case in capture.CASES:
            lines = [line.replace("blocked=1", "blocked=0").replace("blocked=6", "blocked=0")
                     if line.startswith("W1 bdl case=" + case + " ") else line for line in fixture()]
            report = FakePort(lines).run()
            self.assertEqual(report["ok"], case in ("blank", "state_a", "state_b", "both", "version"))

    def test_usb_identity_and_deadline(self):
        device = SimpleNamespace(device="COM3", vid=0x303A, pid=0x1001, serial_number="synthetic")
        digest = hashlib.sha256(device.serial_number.encode()).hexdigest()
        self.assertTrue(capture.wait_device("COM3", digest, lambda: [device]))
        for invalid in (None, "", "0" * 64, digest.upper(), digest[:-1]):
            self.assertFalse(capture.wait_device("COM3", invalid, lambda: [device]))
        self.assertFalse(capture.wait_device("COM4", digest, lambda: [device]))
        self.assertFalse(capture.wait_device("COM3", digest, lambda: [device, device]))
        for changes in ({"vid": 1}, {"pid": 1}, {"serial_number": None},
                        {"serial_number": ""}, {"serial_number": "swapped"}):
            wrong = SimpleNamespace(**{**vars(device), **changes})
            self.assertFalse(capture.wait_device("COM3", digest, lambda: [wrong]))
        self.assertFalse(capture.wait_device("COM3", hashlib.sha256(b"").hexdigest(),
                                             lambda: [SimpleNamespace(device="COM3", vid=0x303A,
                                                                      pid=0x1001, serial_number="")]))
        now = [0]
        self.assertFalse(capture.wait_device("COM3", digest, list, lambda: now[0],
                                             lambda t: now.__setitem__(0, now[0] + int(t * 1e9))))
        self.assertEqual(now[0], 30_000_000_000)

    def test_recheck_before_hello(self):
        device = SimpleNamespace(device="COM3", vid=0x303A, pid=0x1001, serial_number="synthetic")
        digest = hashlib.sha256(device.serial_number.encode()).hexdigest()
        moved = SimpleNamespace(**{**vars(device), "device": "COM4"})
        swapped = SimpleNamespace(**{**vars(device), "serial_number": "replacement"})
        for second in ([], [moved], [swapped], [device]):
            serial = MagicMock()
            tools = MagicMock()
            tools.list_ports.comports.side_effect = [[device], second]
            with patch.dict(sys.modules, {"serial": serial, "serial.tools": tools}), \
                    patch.object(capture, "receive", return_value={"ok": True}) as receive:
                report = capture.capture("COM3", "suspend", digest)
            self.assertEqual(tools.list_ports.comports.call_count, 2)
            self.assertEqual(report["ok"], second == [device])
            if report["ok"]:
                receive.assert_called_once_with(serial.Serial.return_value, "suspend")
            else:
                receive.assert_not_called()
                serial.Serial.return_value.write.assert_not_called()
                self.assertEqual(report["error"], "device_changed")
            self.assertNotIn(device.serial_number, json.dumps(report))
            self.assertNotIn(digest, json.dumps(report))

    def test_cli_rejects_missing_or_invalid_identity_privately(self):
        args = ["capture", "--port", "COM3", "--variant", "suspend", "--out", ".ci/wave1-test.json"]
        for extra in ([], ["--device-sha256", "A" * 64], ["--device-sha256", "invalid-private"]):
            with patch.object(sys, "argv", args + extra), patch.object(sys, "stderr", io.StringIO()) as err, \
                    patch.object(capture, "capture") as run:
                with self.assertRaises(SystemExit) as exit_info:
                    capture.main()
                self.assertEqual(exit_info.exception.code, 2)
                run.assert_not_called()
                self.assertNotIn("invalid-private", err.getvalue())
                self.assertNotIn("A" * 64, err.getvalue())


if __name__ == "__main__":
    unittest.main()
