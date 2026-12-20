# SPDX-License-Identifier: Apache-2.0
"""Run the Wave 3 SDK-to-NOR suite with IDF 6.1.1 Python and native GCC/G++."""
import argparse
import json
from pathlib import Path
import shutil
import sys
import tempfile

# No generated objects or Python caches in the source tree or the IDF checkout.
sys.dont_write_bytecode = True
from host_build import ROOT, build_host

sys.path.insert(0, str(ROOT / "scripts"))
from s31_factory import build as factory
from stream import Rig, digest
import scenarios
from faults import fault_boots


def image_info(path):
    return dict(path=path.name, size=path.stat().st_size, sha256=digest(path))


def verify(rig, original, final):
    rig.check(len(rig.rounds) == 20 and len({r["script_crc32"] for r in rig.rounds}) == 20,
              "20 different source CRCs")
    rig.check(rig.dropped == 3 and rig.compile_stops == 1, "three ACK losses and one compiler STOP")
    rig.check([b["skills"] for b in rig.boots] == [6, 7, 5], "factory, retained and tombstoned registries")
    first, second, last = rig.boots
    rig.check(original["size"] == final["size"] == factory.SIZE, "both images exactly 3 MiB")
    rig.check(original["sha256"] == first["before"] and first["after"] == second["before"]
              and second["after"] == last["before"] and last["after"] == final["sha256"],
              "each cold boot reads the exact previous NOR bytes")
    rig.check(first["startup"]["syncs"] == 3, "fresh factory QRP1 marker transaction")
    keys = ("erases", "writes", "programmed", "syncs")
    for index, boot in enumerate((first, second), 1):
        rig.check(boot["before"] != boot["after"] and all(boot[k] > boot["startup"][k] for k in keys),
                  f"boot {index} durable mutations after startup")
    rig.check(all(b["startup"][k] == 0 for b in (second, last) for k in keys),
              "migrated cold starts cause no media mutations")
    rig.check(all(last[k] == 0 for k in keys) and last["before"] == last["after"],
              "read-only final boot leaves NOR byte-identical")


def run(out):
    report = out / "report.json"
    evidence = dict(ok=False, passed=0, total=0, checks=[], rounds=[], boots=[], faults=[])
    # Invalidate the previous PASS before any compilation or firmware work.
    report.write_text(json.dumps(evidence), encoding="utf-8")
    rig = None
    try:
        with tempfile.TemporaryDirectory(prefix="s31-native-") as directory:
            tmp = Path(directory)
            exe, env = build_host(tmp, factory.idf_root() / "components")
            original = out / "factory.bin"
            original.write_bytes(factory.build(factory.payload()))
            evidence["factory"] = image_info(original)
            shutil.copyfile(original, tmp / "case.bin")
            rig = Rig(tmp, exe, env)
            try:
                rig.boot()
                scenarios.run(rig)
                rig.shutdown()
                final = out / "after.bin"
                shutil.copyfile(tmp / "after.bin", final)
                evidence["after"] = image_info(final)
                verify(rig, evidence["factory"], evidence["after"])
                fault_boots(rig, factory)
            finally:
                rig.close()
        evidence["ok"] = True
    except Exception as error:
        evidence["error"] = f"{type(error).__name__}: {error}"
        raise
    finally:
        if rig:
            evidence.update(checks=rig.checks, rounds=rig.rounds, boots=rig.boots, faults=rig.faults,
                            dropped=rig.dropped, compile_stops=rig.compile_stops)
        evidence.update(passed=sum(c["ok"] for c in evidence["checks"]), total=len(evidence["checks"]))
        report.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    print(f"e2e: {evidence['passed']}/{evidence['total']} checks PASS")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="evidence directory (default: new system temp directory)")
    args = parser.parse_args()
    output = args.out.resolve() if args.out else Path(tempfile.mkdtemp(prefix="s31-e2e-"))
    output.mkdir(parents=True, exist_ok=True)
    print(f"Host E2E evidence {output}", flush=True)
    run(output)
