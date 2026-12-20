# SPDX-License-Identifier: Apache-2.0
"""Cold boots with no volume and with an intact volume but two torn journals."""
from pathlib import PurePosixPath
import zlib

from s31_lua import DeviceError


def rejected(rig, label, call, expected="storage_unavailable"):
    try:
        call()
    except DeviceError as exc:
        rig.check(str(exc) == expected, f"{label} rejected ({exc})")
        return str(exc)
    raise AssertionError(f"{label} unexpectedly succeeded")


def exercise(rig, name, image, builtins):
    (rig.tmp / "case.bin").write_bytes(image)
    client = rig.boot(fault=name)
    record = rig.record
    blank = name == "blank"
    reason = "storage_invalid_or_uninitialized" if blank else "journal_corrupt"
    rig.check(not record["ready"] and record["volume_ready"] == (not blank)
              and record["reason"] == reason, f"{name} failed at expected storage layer")
    rig.check(record["startup"]["legacy_opens"] == 0, f"{name} no legacy profile lookup")
    rig.check(client.device_info()["phase"] == "local", f"{name} local control available")
    rig.check(not client.all("status")["latched"], f"{name} engine available")
    views = rig.wake()
    if blank:
        rig.check(record["skills"] == len(views) == len(builtins) == 6, "six firmware skills without DATA")
        for stem, source in builtins.items():
            rig.check(views[stem]["live"] and views[stem]["source"] == source,
                      f"firmware fallback {stem} exact source")
        record["duration"] = rig.invoke("duration", {"seconds": 7384})
        rig.check(record["duration"] == "2小时3分钟4秒", "firmware fallback executes duration")
    else:
        rig.check(record["skills"] == 0 and not views, "corrupt journals suppress firmware fallback")
        record["duration"] = rejected(rig, "corrupt journals duration",
                                      lambda: rig.invoke("duration", {"seconds": 7384}), "invalid_call")

    rejected(rig, f"{name} catalog", lambda: client.list_files("script"))
    rejected(rig, f"{name} delete", lambda: client.delete("script", "duration", "1", "1"))
    # SDK upload does a list first. Send the actual upload protocol here so
    # the read-only rejection is also tested at the write boundary.
    source = b"return 42"
    command = client._command
    begin = command(f"script begin fault_test {len(source)} {zlib.crc32(source):08x} 0")
    rig.check(begin["offset"] == 0, f"{name} begin accepted")
    data = command(f"script data 0 {source.hex()}")
    rig.check(data["offset"] == len(source), f"{name} valid upload buffered")
    record["commit_error"] = rejected(rig, f"{name} commit", lambda: command("script commit"))
    rig.check(rig.wake() == views, f"{name} registry unchanged after rejected mutations")
    rig.shutdown()
    rig.check(record["before"] == record["after"], f"{name} byte-identical NOR")
    rig.check(all(record[k] == 0 for k in ("erases", "writes", "programmed", "syncs")),
              f"{name} zero erase, write and sync activity")


def fault_boots(rig, factory):
    files = factory.payload()
    names = [PurePosixPath(key).stem for key in files if key.startswith("skills/")]
    builtins = {name: files[f"scripts/{name}.lua"] for name in names}
    exercise(rig, "blank", b"\xff" * factory.SIZE, builtins)
    for slot in ("state/j0.bin", "state/j1.bin"):
        files[slot] = b"\x5a" * len(files[slot])
    exercise(rig, "journal_corrupt", factory.build(files), builtins)
