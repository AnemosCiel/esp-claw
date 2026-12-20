# SPDX-License-Identifier: Apache-2.0
"""Build the production seed and CLI adapters against the Host transaction backend."""
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
STORE = APP / "components/data_store"
LUA = APP / "components/qwen_realtime/lua"
PACK = LUA / "pack_skills.py"
checks = 0


def check(ok, message):
    global checks
    if not ok:
        raise AssertionError(message)
    checks += 1


def verify_manifest():
    pack = runpy.run_path(str(PACK))
    files = pack["seed_files"]()
    legacy = pack["default_files"]()
    check(len(files) == 18 and len(legacy) == 6, "factory count")
    for path, source in legacy.items():
        check(files["scripts/" + path] == source.encode(), path)
    for name in ("device_status", "duration", "light_scene", "local_time", "percentage", "unit_convert"):
        folder = LUA / "skills" / name
        item, schema, row = pack["package"](folder, legacy)
        data = files[f"skills/{name}.json"]
        meta = json.loads(data)
        check(meta["name"] == name and item["name"] == "skill_" + name, name)
        check(meta["realtime"]["parameters"] == schema and item["description"] == meta["description"], name)
        source = files[f"scripts/{name}.lua"].decode()
        check(".source = " + pack["literal"](source) in row, name)
        check(".allow_light = " + json.dumps(meta["realtime"].get("allow_light", False)) in row, name)
    return files


def run(tmp, cc):
    files = verify_manifest()
    exe = tmp / "seed.exe"
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    subprocess.run([sys.executable, "-B", PACK, LUA / "skills", tmp / "qr_skill_bundle.h"],
                   cwd=tmp, check=True)
    includes = [tmp, HERE / "mocks", ROOT / "tests/qwen_realtime/config_mocks",
                ROOT / "components/claw_modules/claw_core/include", STORE / "include",
                STORE, LUA, APP / "main"]
    sources = [HERE / "test_seed.c", LUA / "qr_script_store.c", APP / "main/realtime_control_platform.c",
               APP / "main/realtime_lua_commands.c",
               STORE / "txn/io.c", STORE / "txn/txn.c", STORE / "txn/catalog.c"]
    subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
                    "-DQR_SCRIPT_DATA_STORE=1", "-DDATA_STORE_TEST=1", *(f"-I{path}" for path in includes),
                    *sources, "-o", exe], cwd=tmp, env=env, check=True)

    def boot(case, mode):
        global checks
        folder = tmp / case
        data = folder / "data"
        data.mkdir(parents=True, exist_ok=True)
        result = subprocess.run([exe, mode], cwd=folder, env=env, timeout=30, stdout=subprocess.PIPE)
        if mode in ("file", "marker"):
            check(result.returncode == 77, f"cut not reached: {mode}")
        else:
            result.check_returncode()
            checks += int(result.stdout)
        return data

    def contents(data):
        return {p.relative_to(data).as_posix(): p.read_bytes()
                for name in ("scripts", "skills") for p in (data / name).rglob("*") if p.is_file()}

    data = boot("empty", "seed")
    check(contents(data) == files, "firmware differs from factory")
    factory = runpy.run_path(str(ROOT / "scripts/s31_factory/build.py"))["payload"]()
    check(set(factory) == set(files) | {"state/j0.bin", "state/j1.bin", "state/seed.ok"},
          "factory manifest")
    for name, body in factory.items():
        target = tmp / "factory/data" / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(body)
    check(contents(boot("factory", "restart")) == files, "factory boot rewrote defaults")
    boot("empty", "cli")
    check((data / "scripts/demo.lua").read_bytes() == b"a", "CLI script")
    check((data / "scripts/lib/1_Custom/init.lua").read_bytes() == b"a", "CLI library")
    for path in ("scripts/espclaw_units.lua", "scripts/lib/espclaw_units/init.lua",
                 "scripts/light_scene.lua", "skills/light_scene.json"):
        (data / path).unlink()
    remaining = contents(data)
    boot("empty", "restart")
    check(contents(data) == remaining, "deleted defaults resurrected")

    data = boot("partial", "cut")
    check(len(contents(data)) == 7, "partial seed")
    edited = "scripts/espclaw_units.lua"
    (data / edited).write_bytes(b"return 9")
    boot("partial", "mark")
    expected = dict(files)
    expected[edited] = b"return 9"
    check(contents(data) == expected, "retry overwrote edit")
    boot("partial", "seed")
    check(contents(data) == expected, "marker retry overwrote edit")
    boot("partial", "restart")
    check(contents(boot("independent", "migration")) == files, "migration suppressed seed")
    boot("independent", "migrated")

    for stage, recovery in (("file", "seed"), ("marker", "restart")):
        boot(stage, stage)
        data = boot(stage, recovery)
        check(contents(data) == files, f"power cut at {stage}")
    boot("marker", "delete")
    boot("marker", "restart")
    check(not (data / "scripts/duration.lua").exists(), "committed delete resurrected")

    conflict = tmp / "conflict/data/scripts/lib"
    conflict.parent.mkdir(parents=True)
    conflict.write_bytes(b"preserve")
    boot("conflict", "conflict")
    check(conflict.read_bytes() == b"preserve", "ancestor conflict")
    conflict.unlink()
    leaf = conflict.parent / "espclaw_duration.lua"
    leaf.mkdir()
    boot("conflict", "conflict")
    check(leaf.is_dir(), "leaf conflict")
    leaf.rmdir()
    check(contents(boot("conflict", "seed")) == files, "repair failed")


if __name__ == "__main__":
    compiler = Path(sys.argv[1] if len(sys.argv) > 1 else os.getenv("HOST_CC") or "D:/msys64/ucrt64/bin/gcc.exe")
    (ROOT / ".ci").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".ci", prefix="b4-seed-") as directory:
        run(Path(directory), compiler.resolve())
    print(f"seed: {checks}/{checks} checks PASS")
