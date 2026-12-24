# SPDX-License-Identifier: Apache-2.0
"""Wave 4 Host integration. Run with IDF 6.1.1 Python and native GCC/G++."""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zlib

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tests/s31_wave3/e2e"), str(ROOT / "scripts")]
from s31_factory import build as factory
from build import build_host

COUNTERS = ("erases", "writes", "programmed", "syncs")
OLD = ("before_data", "after_data", "prepare_torn")
NEW = ("prepare_sync", "after_prepare", "after_backup", "after_publish", "after_verify",
       "commit_torn", "commit_sync", "after_commit", "after_cleanup")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encode(obj):
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode()


def initial():
    people = []
    for slot in range(1, 4):
        items = [f"slot{slot} item{i}" for i in range(10)]
        items[2], items[4] = "refilled", "updated"
        people.append(dict(relation=f"person{slot}", care="", memories=items))
    return dict(version="QRP2", revision="42", active=3, soul="shared", styles=["", "calm", ""],
                people=people), dict(v=1, level=47, muted=True, check=80)


def page(profile, slot):
    person = profile["people"][slot - 1] if slot else dict(relation="", care="", memories=[""] * 10)
    return dict(slot=slot, active=profile["active"], revision=profile["revision"], soul=profile["soul"],
                relation=person["relation"], care=person["care"],
                styles=dict(zip(("Momo", "Cici", "Tina"), profile["styles"])),
                **{f"memory{i}": s for i, s in enumerate(person["memories"], 1)})


def save(profile, slot, activate):
    body = page(profile, slot)
    del body["active"]
    return dict(body, op="save", sourceSlot=slot, activate=activate)


class Suite:
    def __init__(self, tmp, report):
        self.tmp = tmp
        self.report = report
        self.ev = report["evidence"]
        self.exe, self.env = build_host(tmp, factory.idf_root() / "components")
        self.files = factory.payload(wave4=True)
        self.catalog = [1] + [[path, 1, len(data), zlib.crc32(data)]
                             for path, data in sorted(self.files.items())
                             if path.startswith(("scripts/", "skills/"))]

    def check(self, ok, label):
        if not ok:
            raise AssertionError(label)
        self.report["checks"].append(label)

    def boot(self, image, op, expected=None, *, label=None, stage=None, request=None,
             status=200, readonly=False, fault=False):
        name = label or op
        self.report["running"] = name
        src, dst = self.tmp / "case.bin", self.tmp / "after.bin"
        dst.unlink(missing_ok=True)
        src.write_bytes(image)
        before = sha(src.read_bytes())
        args = [self.exe, op] + ([stage] if stage else [])
        proc = subprocess.run(args, cwd=self.tmp, env=self.env, timeout=25, stdout=subprocess.PIPE,
                              input=encode(request) if request else b"")
        if proc.returncode != (73 if stage else 0):
            raise RuntimeError(f"{name} exited {proc.returncode}")
        after = dst.read_bytes()
        self.check(len(image) == len(after) == factory.SIZE and before == sha(image),
                   f"{name} full NOR input and output")
        lines = proc.stdout.splitlines()
        stats = json.loads(lines.pop())
        rec = dict(name=op if op in ("cold", "recovery") else name,
                   before=before, after=sha(after), people_sha256=None, volume_sha256=None, **stats)
        if readonly:
            self.check(before == rec["after"] and all(stats[k] == 0 for k in COUNTERS),
                       f"{name} zero writes and unchanged SHA256")
        if stage:
            self.check(not lines and (stage == "before_data" or stats["syncs"] > 0),
                       f"{name} interrupted at requested storage hook")
        elif fault:
            reason = "storage_invalid_or_uninitialized" if op == "blank" else op
            self.check(lines == [reason.encode()], f"{name} read-only at expected layer")
            rec["reason"] = reason
        else:
            p, v = expected
            if request:
                response = json.loads(lines.pop(0))
                reply = page(p, request["slot"]) if status == 200 else None
                self.check(response == dict(status=status, reply=reply), f"{name} profile HTTP {status}")
            state, people, volume, catalog = lines
            # The last slider change superseded the staged write. RAM has
            # a newer value until the following reboot discards it.
            slider = [69, 0, 0] if op == "cancel" else [v["level"], int(v["muted"]), 1]
            self.check(json.loads(state) == [int(p["revision"]), p["active"], *slider],
                       f"{name} loaded revision, slot, level, mute and saved")
            self.check(people == encode(p), f"{name} exact QRP2 and all 30 positions")
            self.check(volume == encode(v), f"{name} exact independent volume record")
            self.check(json.loads(catalog) == self.catalog, f"{name} factory catalog paths/revisions/CRC unchanged")
            rec.update(people_sha256=sha(people), volume_sha256=sha(volume))
        return after, rec

    def normal(self):
        image = factory.build(self.files)
        self.ev["factory"] = sha(image)
        p, v = initial()

        def step(op, **kw):
            nonlocal image
            image, rec = self.boot(image, op, (p, v), **kw)
            self.ev["boots"].append(rec)
            return rec

        first = step("populate")
        self.check(first["syncs"] == 3 * (1 + 42 + 1), "migration, 42 profile transactions, one slider save")
        for slot in range(1, 4):
            step("web", label=f"read-{slot}", request=dict(op="read", slot=slot), readonly=True)
        # The service status and RX reservation can disagree at the edges.
        # Test both independently, including mixed edits to inactive people.
        hot = image
        self.ev["live_profiles"] = []
        update = dict(save(p, 1, False), soul="new shared")
        for mode, key, value in (("web-live", "relation", "person2"), ("web-live", "care", "different"),
                                 ("web-rx", "memory10", "changed"), ("web-status", "memory1", ""),
                                 ("web-live", "activate", True), ("web-live", "revision", "41")):
            hot, rec = self.boot(hot, mode, (p, v), label=f"{mode}-{key}", request=dict(update, **{key: value}),
                                 status=409, readonly=True)
            self.ev["live_profiles"].append(rec)
        # Use a separate image so power-cut tests retain their original baseline.
        live = copy.deepcopy(p)
        for label in ("legacy-soul", "style", "both"):
            body = save(live, 1, False)
            if label != "style":
                live["soul"] = body["soul"] = label
            if label == "legacy-soul":
                for key in ["styles", "sourceSlot", *(f"memory{i}" for i in range(5, 11))]:
                    del body[key]
            else:
                live["styles"][1] = body["styles"]["Cici"] = label
            live["revision"] = str(int(live["revision"]) + 1)
            hot, rec = self.boot(hot, "web-live", (live, v),
                                 label=f"live-{label}", request=body)
            self.ev["live_profiles"].append(rec)
            self.check(rec["syncs"] == 3, f"live-{label} one atomic profile transaction")
        change = save(p, 1, False)
        change.update(memory10="晚饭散步", care="web")
        p["people"][0]["memories"][9] = change["memory10"]
        p["people"][0]["care"] = "web"
        p["revision"] = "43"
        step("web", label="edit-tenth", request=change)
        step("web", label="read-tenth", request=dict(op="read", slot=1), readonly=True)
        step("web", label="stale-revision", request=change, status=409, readonly=True)
        step("web", label="wrong-source", request=dict(save(p, 1, False), sourceSlot=2), status=409, readonly=True)
        for slot, revision in ((0, "44"), (3, "45")):
            body = save(p, slot, True)
            p.update(active=slot, revision=revision)
            step("web", label=f"activate-{slot}", request=body)
            if not slot:
                step("guest", readonly=True)
        step("reject", readonly=True)
        cancelled = step("cancel")
        self.check(cancelled["syncs"] == 2, "memory and slider cancelled after staging without PREPARE")
        step("cold", readonly=True)
        self.ev["final"] = sha(image)
        return image, (p, v)

    def cuts(self, image, old):
        for target in ("people", "volume"):
            p, v = copy.deepcopy(old)
            if target == "people":
                p["revision"] = "46"
                p["people"][2]["memories"][8] = "durable edit"
            else:
                v = dict(v=1, level=88, muted=False, check=167)
            new = (p, v)
            # Successful single-transaction control on the same starting image.
            updated, control = self.boot(image, target, new)
            _, confirm = self.boot(updated, "cold", new, label=target + "-confirmed", readonly=True)
            self.ev["controls"][target] = [control, confirm]
            self.check(control["syncs"] == 3 and updated != image, f"{target} one independent durable change")
            for stage in OLD + NEW:
                prefix = f"{target}-{stage}"
                expected = old if stage in OLD else new
                broken, cut = self.boot(image, target, label=prefix, stage=stage)
                recovered, recovery = self.boot(broken, "recovery", expected, label=prefix + "-recovery")
                _, cold = self.boot(recovered, "cold", expected, label=prefix + "-cold", readonly=True)
                self.check(cut["after"] == recovery["before"] and recovery["after"] == cold["before"],
                           f"{prefix} consecutive process SHA256 chain")
                self.ev["cuts"].append(dict(target=target, stage=stage, expected="old" if stage in OLD else "new",
                                            cut=cut, recovery=recovery, cold=cold))

    def faults(self, expected):
        files = self.files.copy()
        # A volume alone must prevent an unjournaled disk from looking fresh.
        files["profile/volume.json"] = encode(expected[1])
        cases = {"blank": b"\xff" * factory.SIZE, "profile_missing_journal": factory.build(files)}
        files["profile/people.json"] = encode(expected[0])
        for path in ("state/j0.bin", "state/j1.bin"):
            files[path] = b"\x5a" * factory.SECTOR
        cases["journal_corrupt"] = factory.build(files)
        for name, image in cases.items():
            _, rec = self.boot(image, name, fault=True, readonly=True)
            self.ev["faults"].append(rec)


def run(out):
    result = dict(suite="integration4", ok=False, passed=0, total=0, checks=[],
                  evidence=dict(boots=[], controls={}, cuts=[], faults=[]))

    def write():
        if out:
            (out / "report.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")

    write()
    try:
        with tempfile.TemporaryDirectory(prefix="s31-w4-") as directory:
            suite = Suite(Path(directory), result)
            image, old = suite.normal()
            suite.cuts(image, old)
            suite.faults(old)
        del result["running"]
        result["ok"] = True
    except Exception as exc:
        result["error"] = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        result["passed"] = len(result["checks"])
        result["total"] = result["passed"] + int(not result["ok"])
        write()
    print(f"integration4: {result['passed']}/{result['total']} checks PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="optional report directory")
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
    run(args.out)
