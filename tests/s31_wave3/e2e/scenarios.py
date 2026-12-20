# SPDX-License-Identifier: Apache-2.0
"""Wave 3 end-to-end checks against the SDK and the mounted Host device."""

import json
import time
import zlib

from s31_lua import DeviceError, UnknownResult


DEMO = "demo_calc"
LIMIT = 12288
FACTORY = {"device_status", "duration", "light_scene", "local_time", "percentage", "unit_convert"}


def _crc(data):
    return f"{zlib.crc32(data):08x}"


def _manifest(name, version, libs=(), maximum=100):
    schema = {
        "type": "object",
        "properties": {"x": {"type": "integer", "minimum": 0, "maximum": maximum}},
        "required": ["x"],
        "additionalProperties": False,
    }
    doc = {"name": name, "description": f"Calculate version {version}",
           "realtime": {"parameters": schema}}
    if libs:
        doc["libs"] = list(libs)
    return (json.dumps(doc, separators=(",", ":")) + "\n").encode()


def _padded(body, size=LIMIT):
    return (body + b"\n--").ljust(size - 1, b"p") + b"\n"


def _reject(rig, label, operation, *codes, error=DeviceError):
    try:
        operation()
    except error as exc:
        rig.check(not codes or str(exc) in codes, f"{label} rejected ({exc})")
    else:
        rig.check(False, f"{label} unexpectedly succeeded")


def _deny_call(rig, label, name, args):
    # A busy voice worker or a Lua runtime error is not a validation denial.
    _reject(rig, label, lambda: rig.invoke(name, args), "invalid_call")


def _verify(rig, kind, name, rev, body):
    client = rig.client
    label = f"{kind} {name} rev {rev}"
    listed = client.list_files(kind)
    rows = [row for row in listed["items"] if row["name"] == name]
    rig.check(len(rows) == 1, f"{label} listed once")
    info = client.info(kind, name)
    for origin, row in (("list", rows[0]), ("info", info)):
        rig.check(row["rev"] == rev, f"{label} {origin} revision")
        rig.check(row["source_bytes"] == len(body), f"{label} {origin} length")
        rig.check(row["crc32"].lower() == _crc(body), f"{label} {origin} CRC32")
    actual = client.read(kind, name, rev)
    rig.check(len(actual) == len(body), f"{label} read length")
    rig.check(_crc(actual) == _crc(body), f"{label} read CRC32")
    rig.check(actual == body, f"{label} exact readback")
    return info["rev"], _crc(actual)


def _absent(rig, kind, name):
    rows = rig.client.list_files(kind)["items"]
    rig.check(all(row["name"] != name for row in rows), f"{kind} {name} absent from list")
    _reject(rig, f"{kind} {name} info", lambda: rig.client.info(kind, name), "not_found")


def _rounds(rig):
    client = rig.client
    rev = "0"
    previous = None
    rig.check(DEMO not in rig.wake(), "demo not seeded")
    for i in range(1, 21):
        source = _padded(f"return tostring(args.x+{i})".encode())
        manifest = _manifest(DEMO, i)
        label = f"demo round {i}"
        rig.check(len(source) == LIMIT and source != previous, f"{label} distinct 12 KiB source")
        rig.check(0 < len(manifest) <= 1024, f"{label} manifest size")
        result = client.upload("script", DEMO, source, rev, manifest, rev)
        rig.check(int(result["rev"]) > int(rev), f"{label} advancing commit")
        rev = result["rev"]
        script_rev, read_crc = _verify(rig, "script", DEMO, rev, source)
        skill_rev, manifest_crc = _verify(rig, "skill", DEMO, rev, manifest)
        rig.check(script_rev == skill_rev, f"{label} atomic revision")
        held = rig.snapshot()
        if previous is None:
            rig.check(DEMO not in held, "new skill hidden before wake")
            _deny_call(rig, "invoke before first wake", DEMO, {"x": 41})
        else:
            rig.check(held[DEMO]["live"] and held[DEMO]["source"] == previous,
                      f"{label} previous snapshot retained")
            rig.check(rig.invoke(DEMO, {"x": 41}) == str(40 + i), f"{label} previous execution")
        current = rig.wake()[DEMO]
        rig.check(current["live"] and current["source"] == source, f"{label} refreshed source")
        rig.check(rig.invoke(DEMO, {"x": 41}) == str(41 + i), f"{label} refreshed execution")
        rig.rounds.append({
            "index": i, "script_bytes": len(source), "script_crc32": _crc(source),
            "read_crc32": read_crc, "manifest_crc32": _crc(manifest),
            "manifest_read_crc32": manifest_crc, "script_rev": script_rev,
            "skill_rev": skill_rev, "listed": True,
        })
        previous = source
    return rev, previous, manifest


def _conflicts(rig, rev, source, manifest):
    client = rig.client
    stale = rig.rounds[0]["script_rev"]
    other = b"return 'unexpected'"
    _reject(rig, "legacy create over existing", lambda: client.upload("script", DEMO, other),
            "rev_conflict")
    _reject(rig, "stale script CAS", lambda: client.upload("script", DEMO, other, stale,
                                                           manifest, rev), "rev_conflict")
    _reject(rig, "stale skill CAS", lambda: client.upload("script", DEMO, other, rev,
                                                          manifest, stale), "rev_conflict")
    _reject(rig, "stale delete", lambda: client.delete("script", DEMO, rev, stale), "rev_conflict")
    _reject(rig, "unpaired delete", lambda: client.delete("script", DEMO, rev),
            "paired_revision_required")
    _reject(rig, "stale read", lambda: client.read_chunk("script", DEMO, 0, stale), "rev_conflict")
    _reject(rig, "stale listing", lambda: client.list_page("script", 0, stale), "rev_conflict")
    for name in ("../demo_calc", "demo_calc.lua", "COM1", "Demo_calc"):
        _reject(rig, f"device path {name}", lambda: client._command(f"script info {name}"),
                "invalid_name")
    _reject(rig, "case alias write", lambda: client._command("script begin DEMO_CALC 1 00000000 0"),
            "invalid_name")
    _reject(rig, "script limit", lambda: client._command("script begin huge 12289 00000000 0"),
            "entry_too_large")
    _reject(rig, "skill limit", lambda: client._command("skill begin huge 1025 00000000 0"),
            "entry_too_large")
    _verify(rig, "script", DEMO, rev, source)
    _verify(rig, "skill", DEMO, rev, manifest)


def _partial(rig, name, source):
    command = rig.client._command
    begin = command(f"script begin {name} {len(source)} {_crc(source)} 0")
    rig.check(begin["offset"] == 0, f"{name} upload started")
    data = command(f"script data 0 {source[:4].hex()}")
    rig.check(data["offset"] == 4, f"{name} partial transfer")
    return f"script data 4 {source[4:].hex()}"


def _rearm(rig, label):
    client = rig.client
    deadline = time.monotonic() + 3
    status = client.all("status")
    rig.check(status["latched"], f"{label} stop latched")
    while not status["quiescent"] and time.monotonic() < deadline:
        time.sleep(0.005)
        status = client.all("status")
    rig.check(status["quiescent"], f"{label} quiescent before arm")
    rig.check(not client.all("arm")["latched"], f"{label} rearmed")


def _interruptions(rig):
    source = b"return 'must never publish'"
    tail = _partial(rig, "aborted", source)
    rig.check(rig.client.abort("script")["aborted"], "explicit abort")
    _reject(rig, "aborted upload tail", lambda: rig.client._command(tail), "no_upload")
    _absent(rig, "script", "aborted")
    tail = _partial(rig, "disconnected", source)
    client = rig.reconnect()
    rig.check(client.device_info()["phase"] == "local", "disconnect re-handshake")
    _reject(rig, "disconnected upload tail", lambda: client._command(tail), "no_upload")
    _absent(rig, "script", "disconnected")
    dropped = rig.dropped
    rig.drop_ack()
    _reject(rig, "lost info ACK", lambda: client.info("script", DEMO), error=TimeoutError)
    rig.check(rig.dropped == dropped + 1, "info ACK actually dropped")
    _reject(rig, "broken link gated", lambda: client.info("script", DEMO), error=UnknownResult)
    client = rig.reconnect()
    rig.check(client.info("script", DEMO)["rev"] == rig.rounds[-1]["script_rev"],
              "reconnected revision")
    tail = _partial(rig, "interrupted", source)
    rig.check(client.all("stop")["latched"], "mid-transfer stop ACK")
    _rearm(rig, "mid-transfer")
    _reject(rig, "old transfer tail after arm", lambda: client._command(tail), "stopped", "no_upload")
    _reject(rig, "old transfer commit after arm", lambda: client._command("script commit"), "no_upload")
    _absent(rig, "script", "interrupted")
    hits = rig.compile_stops
    rig.stop_on_compile()
    _reject(rig, "stop during paired compile",
            lambda: client.upload("script", "cancelled", _padded(source), "0",
                                  _manifest("cancelled", 1)),
            "cancelled", "stopped")
    rig.check(rig.compile_stops == hits + 1, "compiler stop hook hit")
    _rearm(rig, "mid-compile")
    _reject(rig, "old compile commit after arm", lambda: client._command("script commit"), "no_upload")
    _absent(rig, "script", "cancelled")
    _absent(rig, "skill", "cancelled")


def _user_skill(rig):
    name = "user_calc"
    source = b"return tostring(args.x*2)"
    manifest = _manifest(name, 1)
    client = rig.client
    dropped = rig.dropped
    rig.drop_ack("script commit")
    result = client.upload("script", name, source, "0", manifest)
    rig.check(rig.dropped == dropped + 1, "paired commit ACK dropped")
    rig.check(result.get("reconciled") is True, "SDK reconciled lost paired commit ACK")
    rev = result["rev"]
    _verify(rig, "script", name, rev, source)
    _verify(rig, "skill", name, rev, manifest)
    # Identical bytes already exist. Losing the create-only rejection must
    # not turn a stale revision into evidence of a successful second commit.
    rig.drop_ack("script commit")
    _reject(rig, "lost rejection with identical pre-existing pair",
            lambda: client.upload("script", name, source, "0", manifest), error=UnknownResult)
    rig.check(rig.dropped == dropped + 2, "create-only rejection actually dropped")
    client = rig.reconnect()
    rig.check(client.info("script", name)["rev"] == rev, "rejected script revision unchanged")
    rig.check(client.info("skill", name)["rev"] == rev, "rejected manifest revision unchanged")
    rig.check(name not in rig.snapshot(), "reconnection does not activate new skill")
    rig.check(rig.wake()[name]["live"], "user skill admitted")
    rig.check(rig.invoke(name, {"x": 21}) == "42", "user skill valid integer")
    for args in ({}, {"x": "21"}, {"x": True}, {"x": 1.5}, {"x": -1}, {"x": 101},
                 {"x": 21, "y": 1}):
        _deny_call(rig, f"invalid arguments {args}", name, args)

    light = json.loads(manifest)
    light["realtime"]["allow_light"] = True
    for why, invalid in (("malformed", b"{"), ("wrong name", _manifest("other", 1)),
                         ("self-granted light", json.dumps(light).encode())):
        _reject(rig, f"paired manifest {why}",
                lambda: client.upload("script", name, b"return 'bad'", rev, invalid, rev),
                "invalid_manifest")
    _reject(rig, "script-only syntax revalidation",
            lambda: client.upload("script", name, b"return +", rev), "syntax")
    _verify(rig, "script", name, rev, source)
    _verify(rig, "skill", name, rev, manifest)
    replacement = b"return tostring(args.x*3)"
    script_rev = client.upload("script", name, replacement, rev)["rev"]
    rig.check(rig.invoke(name, {"x": 21}) == "42", "script-only edit held until wake")
    rig.check(rig.wake()[name]["source"] == replacement, "script-only replacement activated")
    rig.check(rig.invoke(name, {"x": 21}) == "63", "script-only replacement executes")
    _verify(rig, "skill", name, rev, manifest)
    rig.check(client.delete("skill", name, rev)["deleted"], "delete standalone manifest")
    rig.check(not rig.snapshot()[name]["live"], "standalone delete revokes held skill")
    _deny_call(rig, "invoke revoked standalone skill", name, {"x": 21})
    _absent(rig, "skill", name)
    _verify(rig, "script", name, script_rev, replacement)
    created = client.upload("skill", name, manifest, "0")["rev"]
    rig.check(not rig.snapshot()[name]["live"], "recreation cannot revive revoked snapshot")
    _deny_call(rig, "invoke recreated skill before wake", name, {"x": 21})
    rig.check(rig.wake()[name]["live"], "standalone manifest created")
    _verify(rig, "skill", name, created, manifest)
    restricted = _manifest(name, 2, maximum=20)
    updated = client.upload("skill", name, restricted, created)["rev"]
    _verify(rig, "skill", name, updated, restricted)
    rig.check(rig.invoke(name, {"x": 21}) == "63", "previous schema retained before wake")
    rig.check(rig.wake()[name]["live"], "standalone manifest updated")
    _deny_call(rig, "new maximum after wake", name, {"x": 21})
    rig.check(rig.invoke(name, {"x": 20}) == "60", "inclusive maximum after wake")
    rig.check(client.delete("script", name, script_rev, updated)["deleted"],
              "paired delete with distinct revisions")
    rig.check(not rig.snapshot()[name]["live"], "distinct-revision delete revokes immediately")


def _libraries(rig):
    client = rig.client
    name, lib = "with_lib", "delta"
    library = b"return 5"
    manifest = _manifest(name, 1, [lib])
    body = b"return tostring(args.x+require('delta'))"
    _reject(rig, "missing declared dependency",
            lambda: client.upload("script", name, body, "0", manifest), "not_found")
    lib_rev = client.upload("lib", lib, library, "0")["rev"]
    _verify(rig, "lib", lib, lib_rev, library)
    over = _padded(body, LIMIT - len(library) + 1)
    _reject(rig, "bundle one byte over limit",
            lambda: client.upload("script", name, over, "0", manifest), "bundle_too_large")
    _absent(rig, "script", name)
    _absent(rig, "skill", name)
    exact = _padded(body, LIMIT - len(library))
    rev = client.upload("script", name, exact, "0", manifest)["rev"]
    view = rig.wake()[name]
    rig.check(view["source"] == exact and view["libraries"] == [library], "exact-limit bundle")
    rig.check(rig.invoke(name, {"x": 37}) == "42", "explicit library executes")
    _reject(rig, "referenced library delete", lambda: client.delete("lib", lib, lib_rev),
            "library_in_use")
    _reject(rig, "referenced library replace",
            lambda: client.upload("lib", lib, b"return 6", lib_rev), "library_in_use")
    _reject(rig, "script-only bundle revalidation",
            lambda: client.upload("script", name, over, rev), "bundle_too_large")
    _verify(rig, "lib", lib, lib_rev, library)
    _verify(rig, "script", name, rev, exact)
    rig.check(client.delete("script", name, rev, rev)["deleted"], "remove library reference")
    rig.check(client.delete("lib", lib, lib_rev)["deleted"], "unreferenced library deletable")
    _absent(rig, "lib", lib)


def _factory_delete(rig):
    name = "light_scene"
    client = rig.client
    held = rig.snapshot()
    rig.check(set(held) == FACTORY and held[name]["live"], "all six factory skills present")
    script_rev = client.info("script", name)["rev"]
    skill_rev = client.info("skill", name)["rev"]
    rig.check(int(script_rev) > 0 and int(skill_rev) > 0, "factory pair has live revisions")
    rig.check(client.read("script", name, script_rev) == held[name]["source"],
              "factory script matches held source")
    manifest = json.loads(client.read("skill", name, skill_rev))
    rig.check(manifest["name"] == name, "factory manifest matches held name")
    result = client.delete("script", name, script_rev, skill_rev)
    rig.check(result["deleted"], "factory pair deleted with both revisions")
    rig.check(not rig.snapshot()[name]["live"], "factory skill immediately revoked")
    _deny_call(rig, "held factory skill denied", name, {"scene": "night"})
    _absent(rig, "script", name)
    _absent(rig, "skill", name)


def run(rig):
    rig.check(rig.client.device_info()["phase"] == "local", "initial handshake")
    rev, source, manifest = _rounds(rig)
    _conflicts(rig, rev, source, manifest)
    _interruptions(rig)
    _user_skill(rig)
    _libraries(rig)
    client = rig.reboot()
    _verify(rig, "script", DEMO, rev, source)
    _verify(rig, "skill", DEMO, rev, manifest)
    restored = rig.wake()
    rig.check(restored[DEMO]["source"] == source, "NOR remount retained last pair")
    rig.check(rig.invoke(DEMO, {"x": 41}) == "61", "restored demo executes")
    for name in ("user_calc", "with_lib", "cancelled"):
        rig.check(name not in restored, f"{name} not restored")
        _absent(rig, "script", name)
        _absent(rig, "skill", name)
    rig.check(client.delete("script", DEMO, rev, rev)["deleted"], "demo pair deleted")
    rig.check(not rig.snapshot()[DEMO]["live"], "demo revoked before next wake")
    _deny_call(rig, "immediate demo denial", DEMO, {"x": 41})
    rig.check(DEMO not in rig.wake(), "demo absent at next wake")
    _factory_delete(rig)

    # Keep the final process read-only so the bridge can measure boot writes.
    rig.reboot()
    _absent(rig, "script", DEMO)
    _absent(rig, "skill", DEMO)
    _absent(rig, "script", "light_scene")
    _absent(rig, "skill", "light_scene")
    final = rig.wake()
    rig.check(DEMO not in final, "deleted demo not resurrected by bootstrap")
    rig.check(set(final) == FACTORY - {"light_scene"}, "only five surviving factory skills")
    for name, view in final.items():
        rig.check(view["live"], f"factory survivor {name} live")
    _deny_call(rig, "demo denial after reboot", DEMO, {"x": 41})
