"""Single-run S31 Wave 1 capture. Never store or echo arbitrary console text."""
import argparse
import hashlib
import hmac
import json
from pathlib import Path
import re
import time


CASES = "blank config state_a state_b both version first_io fat_io unmount mutators".split()
LUA = "comment compute globals over".split()
PHASES = "baseline flash bdl".split()
VOLUMES = ["legacy", "fresh"]
STAGES = ("partition wl_init headers fat_mount verify_seed write verify_changed legacy_mount "
          "legacy_build fresh_wl fresh_mount fresh_seed fresh_unmount fresh_wl_release "
          "fresh_raw_release partition_guard").split()
ENUMS = {
    "mode": ["suspend", "xip"], "jedec": ["464018"], "phase": PHASES,
    "stack": ["psram", "internal"], "vol": VOLUMES, "volume": VOLUMES,
    "stage": STAGES, "remount": STAGES, "path": ["wl", "bdl"], "abi": ["5.5.1"],
    "case": CASES + LUA,
    "result": ["PASS", "FAIL", "accept", "entry_too_large", "allocator_failure",
               "compile_memory", "compile_timeout", "compile_error"],
}
HEX = {"nonce": 8, "before": 64, "after": 64, "pes": 2, "per": 2, "rd": 2, "mask": 2}
FLAGS = "blank quota ok enabled checks pa pass injected read_err xip_text xip_ro".split()
SCHEMAS = {}


def schema(kind, fields, label=None):
    SCHEMAS[kind, tuple(fields.split())] = label or kind


schema("READY", "mode jedec nonce blank")
schema("PREFLIGHT", "ok")
schema("LUA", "abi int num", "ABI")
schema("LUA", "case bytes peak us result quota live ok")
schema("KILL_READY", "")
schema("KILL", "board_us closed queued timers ok")
schema("AUDIO_START", "rc")
schema("AUDIO_CFG", "rate frames desc queue ref_ms tx_lag_blk ref_lag_blk pa stack")
schema("AUDIO", "phase dt_us tx_blk rx_blk tx_eof rx_eof tx_gap_us rx_gap_us tx_isr_us "
       "rx_isr_us tx_free_ms rx_free_ms tx_ovf rx_ovf tx_zero tx_bad ref_bad io_bad desc_bad "
       "ref_blk dma_blk skew_blk int_min ps_min ok")
schema("MSPI", "mhz pes per rd mask delay_s delay_r unit_s unit_r enabled checks raw0 raw1 "
       "ticks gap_us sus_seen ok")
schema("FLASH", "sectors pages erase_us prog_us span_us ok")
schema("PROOF", "erase_pairs prog_pairs clear_bad xip_text xip_ro ok")
schema("bdl", "case before", "before")
schema("bdl", "case after", "after")
schema("bdl", "case stage cleanup release_blocked injected", "cleanup")
schema("bdl", "case rc blocked writes erases pass", "reject")
schema("bdl", "stage rc", "build")
schema("bdl", "stage rc close", "legacy_build")
schema("bdl", "vol stage rc close blocked release_e", "write")
schema("bdl", "vol proxy_e hook_e proxy_w hook_w read_err", "proxy_error")
schema("bdl", "vol remount rc close blocked release_blocked", "remount")
schema("bdl", "volume pass", "volume")
schema("bdl", "result rc erases writes violations")
schema("sync", "path i us e file_us fe")
schema("sync_summary", "path n e max_us fe file_max_us")
schema("SCRATCH", "ok")
schema("DONE", "audio bdl lua kill ok")


def parse(line):
    """Exact ASCII record schemas only. The nonce is removed before storage."""
    if not line.startswith(b"W1 ") or len(line) > 512 or not line.isascii():
        return None
    _, kind, *fields = line.decode("ascii").split(" ")
    parts = [field.partition("=") for field in fields]
    label = SCHEMAS.get((kind, tuple(p[0] for p in parts)))
    if not label:
        return None
    record = {"kind": label}
    for key, _, value in parts:
        if key in ENUMS:
            if value not in ENUMS[key]:
                return None
            if key == "case" and (kind == "LUA") != (value in LUA):
                return None
            if key == "result" and (kind == "bdl") != (value in ("PASS", "FAIL")):
                return None
        elif key in HEX:
            if len(value) != HEX[key] or not re.fullmatch("[0-9a-f]+", value):
                return None
        elif key in ("rc", "cleanup", "close"):
            if not re.fullmatch("[0-9a-f]{1,8}", value):
                return None
            value = int(value, 16)
        elif key == "board_us" and value == "-1":
            value = -1
        else:
            if not re.fullmatch("0|[1-9][0-9]{0,9}", value):
                return None
            value = int(value)
            if value > 0xffffffff or (key in FLAGS and value > 1):
                return None
        record[key] = value
    return record


def percentiles(values):
    ordered = sorted(values)
    return {key: ordered[(len(ordered) * p + 99) // 100 - 1]
            for key, p in (("p50", 50), ("p95", 95), ("max", 100))}


def lua_valid(r):
    if r["ok"] != 1 or r["live"] or r["peak"] > 131072:
        return False
    if r["case"] == "over":
        return (r["bytes"] == 12289 and r["result"] == "entry_too_large"
                and not (r["peak"] or r["us"] or r["quota"]))
    if r["bytes"] != 12288 or not r["peak"]:
        return False
    if r["quota"] or r["peak"] > 98304:
        return r["case"] == "globals" and r["result"] == "compile_memory"
    if r["us"] > 25000:
        return r["case"] in ("compute", "globals") and r["result"] == "compile_timeout"
    return r["case"] in ("compute", "comment") and r["result"] == "accept"


def audio_valid(r):
    return (r["ok"] == 1 and all(r[k] for k in
            "dt_us tx_blk rx_blk tx_eof rx_eof ref_blk dma_blk int_min ps_min".split())
            and not any(r[k] for k in
                        "tx_ovf rx_ovf tx_zero tx_bad ref_bad io_bad desc_bad".split())
            and all(0 < r[k] <= 32000 for k in
                    "tx_gap_us rx_gap_us tx_isr_us rx_isr_us".split())
            and all(r[k] in range(0, 81, 16) for k in ("tx_free_ms", "rx_free_ms")))


def mspi_valid(r, variant):
    if (r["ok"] != 1 or not r["mhz"] or not r["ticks"] or r["sus_seen"] > r["ticks"]
            or max(r["raw0"], r["raw1"]) > 3):
        return False
    if variant == "xip":
        return True
    return (r["enabled"] == r["checks"] == 1 and r["pes"] == "75" and r["per"] == "7a"
            and r["rd"] == "35" and r["mask"] == "80"
            and all(r["unit_" + side] in (4, 128) and
                    r["delay_" + side] * r["unit_" + side] >= 50 * r["mhz"] for side in "sr"))


def rejected(case, clean, reject):
    if (not clean or clean["cleanup"] or not reject or not reject["pass"] or not reject["rc"]
            or reject["writes"] or reject["erases"] or clean["release_blocked"] > reject["blocked"]
            or clean["injected"] != (case in ("first_io", "fat_io"))):
        return False
    if case in ("blank", "state_a", "state_b", "both", "version"):
        # WL can reject invalid media before invoking a single mutator.
        return reject["rc"] in (0x10d, 0x109, 0x10a, 0x103, 0xffffffff) or (
            case == "version" and reject["rc"] == 0x106)
    if not reject["blocked"]:
        return False
    if case == "mutators":
        return reject["rc"] == 0x10d and reject["blocked"] == 6 and clean["release_blocked"] == 1
    if case == "unmount":
        return reject["rc"] == 0x103 and clean["release_blocked"] == 1
    if case == "config":
        return reject["rc"] == 0x109
    return reject["rc"] != 0x101


def summarize(variant, records, host_us=None, error=None):
    checks = {}
    stats = {}

    def rows(kind, **match):
        return [r for r in records if r["kind"] == kind
                and all(r.get(k) == v for k, v in match.items())]

    def one(kind, **match):
        found = rows(kind, **match)
        return found[0] if len(found) == 1 else {}

    checks["transport"] = not error
    ready = one("READY")
    checks["handshake"] = bool(ready and ready["mode"] == variant and ready["blank"] == 1)
    abi = one("ABI")
    checks["abi"] = bool(abi and abi["int"] == abi["num"] == 4)
    for case in LUA:
        r = one("LUA", case=case)
        checks["lua." + case] = bool(r and lua_valid(r))
    kill = one("KILL")
    checks["kill.board"] = bool(kill and kill["ok"] and 0 <= kill["board_us"] <= 200000
                                and kill["closed"] == 5 and not kill["queued"] and not kill["timers"])
    checks["kill.host"] = bool(one("KILL_READY") and kill and host_us is not None
                               and 0 < host_us <= 1000000 and 0 <= kill["board_us"] <= host_us)
    cfg = one("AUDIO_CFG")
    checks["audio.config"] = bool(cfg and not rows("AUDIO_START") and
        [cfg[k] for k in "rate frames desc queue ref_ms tx_lag_blk ref_lag_blk pa".split()]
        == [16000, 256, 6, 5, 80, 6, 5, 0])
    for phase in PHASES:
        r = one("AUDIO", phase=phase)
        checks["audio." + phase] = bool(r and audio_valid(r))
    mspi = one("MSPI")
    checks["mspi"] = bool(mspi and mspi_valid(mspi, variant))
    proof = one("PROOF")
    checks["proof"] = bool(proof and proof["ok"] and (
        (not proof["clear_bad"] and not proof["xip_text"] and not proof["xip_ro"]
         and proof["erase_pairs"] <= 64 and proof["prog_pairs"] <= 1024
         and proof["erase_pairs"] + proof["prog_pairs"] > 0) if variant == "suspend"
        else proof["xip_text"] == proof["xip_ro"] == 1))
    flash = one("FLASH")
    checks["flash"] = bool(flash and flash["ok"] and flash["sectors"] == 64 and flash["pages"] == 1024
                           and 0 < flash["erase_us"] <= flash["span_us"]
                           and 0 < flash["prog_us"] <= flash["span_us"])
    for case in CASES:
        before = one("before", case=case)
        after = one("after", case=case)
        clean = one("cleanup", case=case)
        reject = one("reject", case=case)
        checks["bdl." + case] = bool(
            before and after and before["before"] == after["after"]
            and rejected(case, clean, reject))
    for volume in VOLUMES:
        rw = one("write", vol=volume)
        ro = one("remount", vol=volume)
        checks["bdl." + volume] = bool(
            rw and rw["stage"] == "write" and not (rw["rc"] or rw["close"] or rw["blocked"])
            and rw["release_e"] and ro and ro["remount"] == "verify_changed"
            and not (ro["rc"] or ro["close"]) and ro["blocked"] == ro["release_blocked"] == 1
            and one("volume", volume=volume).get("pass") == 1)
    bdl = one("bdl")
    checks["bdl.result"] = bool(bdl and bdl["result"] == "PASS" and not bdl["violations"]
                                and not bdl["rc"] and not rows("proxy_error")
                                and not any(r["rc"] or r.get("close") for r in rows("build") + rows("legacy_build")))
    for path in ("wl", "bdl"):
        samples = rows("sync", path=path)
        summary = one("sync_summary", path=path)
        if samples:
            stats[path] = {key: percentiles([s[key] for s in samples])
                           for key in ("us", "e", "file_us", "fe")}
            stats[path]["n"] = len(samples)
        checks["sync." + path] = bool(
            summary and summary["n"] == 32 and [s["i"] for s in samples] == list(range(32))
            and all((s["e"] > 0) == (path == "bdl") and s["fe"] > 0 for s in samples)
            and all(summary[k] == sum(s[k] for s in samples) for k in ("e", "fe"))
            and summary["max_us"] == stats[path]["us"]["max"]
            and summary["file_max_us"] == stats[path]["file_us"]["max"])
    checks["scratch"] = one("SCRATCH").get("ok") == 1
    done = one("DONE")
    for key in ("audio", "bdl", "lua", "kill", "ok"):
        checks["done." + key] = done.get(key) == 1
    return {"variant": variant, "records": records, "sync": stats, "host_us": host_us,
            "error": error, "checks": checks, "failures": [k for k, v in checks.items() if not v],
            "ok": all(checks.values())}


def receive(port, variant, clock=time.perf_counter_ns):
    """The only permitted transmissions are HELLO, one nonce-bound RUN and one kill-all."""
    records = []
    host_us = None
    kill_start = None
    running = False
    pending = bytearray()
    discard = False

    def report(error=None):
        return summarize(variant, records, host_us, error)

    def send(frame):
        if port.write(frame) != len(frame):
            raise OSError

    try:
        port.reset_input_buffer()
        deadline = clock() + 120_000_000_000
        hello_at = 0
        while clock() < deadline:
            if not running and clock() >= hello_at:
                send(b"W1 HELLO\n")
                # Firmware may still be booting. Never repeat RUN or kill-all.
                hello_at = clock() + 4_000_000_000
            chunk = port.read(max(1, min(512, port.in_waiting)))
            for byte in chunk:
                if byte != 10:
                    if len(pending) < 512:
                        pending.append(byte)
                    else:
                        discard = True
                    continue
                stamp = clock()
                if stamp > deadline:
                    return report("timeout")
                line = bytes(pending).removesuffix(b"\r")
                pending.clear()
                r = None if discard else parse(line)
                discard = False
                if r is None:
                    if line.startswith((b"W1 READY", b"W1 PREFLIGHT")):
                        return report("invalid_preflight")
                    continue
                kind = r["kind"]
                nonce = r.pop("nonce", None)
                if len(records) >= 192:
                    return report("record_limit")
                if kind == "PREFLIGHT":
                    records.append(r)
                    return report("preflight")
                if kind == "READY":
                    records.append(r)
                    if running or r["mode"] != variant or r["blank"] != 1:
                        return report("handshake")
                    send(b"W1 RUN " + nonce.encode("ascii") + b"\n")
                    running = True
                    continue
                if not running:
                    return report("out_of_order")
                records.append(r)
                if kind == "KILL_READY":
                    if kill_start is not None:
                        return report("duplicate_kill")
                    kill_start = clock()
                    send(b"kill-all\n")
                elif kind == "KILL" and kill_start is not None and host_us is None:
                    host_us = (stamp - kill_start + 999) // 1000
                elif kind == "DONE":
                    return report()
    except OSError:
        return report("serial_io")
    return report("timeout")


def valid_digest(value):
    return isinstance(value, str) and bool(re.fullmatch("[0-9a-f]{64}", value))


def matches_device(ports, name, device_sha256):
    if name != "COM3" or not valid_digest(device_sha256):
        return False
    matches = [p for p in ports if p.device == name]
    if len(matches) != 1 or (matches[0].vid, matches[0].pid) != (0x303A, 0x1001):
        return False
    serial_number = getattr(matches[0], "serial_number", None)
    if not isinstance(serial_number, str) or not serial_number.strip():
        return False
    return hmac.compare_digest(hashlib.sha256(serial_number.encode()).hexdigest(), device_sha256)


def wait_device(name, device_sha256, enumerate_ports, clock=time.monotonic_ns, sleep=time.sleep):
    if name != "COM3" or not valid_digest(device_sha256):
        return False
    deadline = clock() + 30_000_000_000
    while clock() < deadline:
        ports = list(enumerate_ports())
        if any(p.device == name for p in ports):
            return matches_device(ports, name, device_sha256)
        sleep(0.2)
    return False


def capture(name, variant, device_sha256):
    try:
        import serial
        from serial.tools import list_ports
        if not wait_device(name, device_sha256, list_ports.comports):
            return summarize(variant, [], error="device_not_verified")
        port = serial.Serial(port=None, baudrate=115200, timeout=0.02, write_timeout=0.5)
        port.dtr = port.rts = False
        port.port = name
        with port:
            # Never wait for a replacement device while holding the original handle.
            if port.port != name or not matches_device(list_ports.comports(), name, device_sha256):
                return summarize(variant, [], error="device_changed")
            return receive(port, variant)
    except ImportError:
        return summarize(variant, [], error="pyserial_missing")
    except Exception:
        # The OS and pyserial may include private device details in exceptions.
        return summarize(variant, [], error="transport_error")


class PrivateParser(argparse.ArgumentParser):
    def error(self, message):
        # argparse's default messages can include a rejected value or raw argv.
        self.exit(2, "Invalid capture arguments or report path. See --help.\n")


def main():
    parser = PrivateParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--port", choices=["COM3"], required=True)
    parser.add_argument("--device-sha256", required=True, metavar="SHA256")
    parser.add_argument("--variant", choices=["suspend", "xip"], required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if not valid_digest(args.device_sha256):
        parser.error("invalid device identity")
    target = args.out.resolve()
    if (target.parent != Path(__file__).resolve().parents[1] / ".ci"
            or not re.fullmatch(r"wave1-[a-zA-Z0-9_.-]+\.json", target.name)):
        parser.error("expected .ci/wave1-*.json")
    try:
        target.parent.mkdir(exist_ok=True)
        with target.open("w", encoding="utf-8") as output:
            report = capture(args.port, args.variant, args.device_sha256)
            json.dump(report, output, sort_keys=True, indent=2)
            output.write("\n")
    except OSError:
        print("W1 report_io_error")
        return 2
    print("W1", args.variant, "PASS" if report["ok"] else "FAIL", *report["failures"])
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
