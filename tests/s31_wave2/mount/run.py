# SPDX-License-Identifier: Apache-2.0
"""Run with an IDF 6.1.1 Python environment and a native GCC/G++ pair."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
OUT = ROOT / ".ci/wave2-mount"
STORE = ROOT / "application/edge_agent/components/data_store"
sys.path.insert(0, str(ROOT / "scripts/s31_factory"))
import build as factory

SECTOR = 4096
A, B, CFG = (n * SECTOR for n in (759, 763, 767))


def compile_host(fixture=HERE / "test_mount.c"):
    idf = factory.idf_root() / "components"
    cc = os.environ.get("HOST_CC") or ("D:/msys64/ucrt64/bin/gcc.exe" if os.name == "nt" else "gcc")
    gcc = Path(shutil.which(cc) or cc).resolve(strict=True)
    cxx = gcc.with_name(gcc.name.replace("gcc", "g++"))
    os.environ["PATH"] = str(gcc.parent) + os.pathsep + os.environ["PATH"]
    mock = OUT / "include"
    # Definitions for these platform services are centralized in host_port.h.
    for name in ("esp_log esp_random esp_rom_crc esp_err sys/lock sdkconfig sys/param "
                 "freertos/FreeRTOS freertos/semphr esp_check esp_compiler esp_flash esp_partition").split():
        header = mock / (name + ".h")
        header.parent.mkdir(exist_ok=True, parents=True)
        header.write_text("", encoding="ascii")
    core = ROOT / "components/claw_modules/claw_core"
    includes = [mock, HERE, STORE, STORE / "include", STORE / "mount", core / "include"]
    includes += [idf / d for d in ("esp_common/include", "esp_blockdev/include", "wear_levelling/include",
                                   "wear_levelling/private_include", "fatfs/src", "fatfs/diskio")]
    flags = ["-O1", "-include", HERE / "host_port.h"] + ["-I" + str(p) for p in includes]
    sources = [idf / "wear_levelling" / (f + ".cpp") for f in
               ("WL_Flash", "Partition", "wear_levelling", "BDL_Access", "wl_blockdev", "crc32")]
    sources += [idf / "fatfs" / (f + ".c") for f in
                ("src/ff", "src/ffunicode", "diskio/diskio", "diskio/diskio_bdl",
                 "diskio/diskio_wl", "vfs/vfs_fat_bdl")]
    sources += [fixture, HERE / "txn_port.c"]
    # Reuse the threaded RTOS shim, but never its fake mount functions.
    shim = HERE.parent / "store/mocks"
    config = STORE.parent / "qwen_realtime/config"
    shared_json = STORE.parent / "s31_json"
    cjson = STORE.parent.parent / "managed_components/espressif__cjson/cJSON"
    profile_mocks = ROOT / "tests/qwen_realtime/profile_mocks"
    store_sources = [STORE / "data_store.c", STORE / "txn/txn.c", STORE / "txn/catalog.c", STORE / "kv/kv.c",
                     core / "src/claw_paths.c", shim / "runtime.c", HERE / "profile_case.c",
                     config / "qr_profile.c", config / "qr_profile_nvs.c",
                     shared_json / "s31_json.c", cjson / "cJSON.c"]
    store_flags = ["-O1", "-pthread"] + [
        "-I" + str(p) for p in (STORE, STORE / "include", core / "include", shim,
                                config, shared_json / "include", cjson, profile_mocks)]
    objects = []
    for src in sources + store_sources:
        compiler = [cxx, "-std=gnu++17"] if src.suffix == ".cpp" else [gcc, "-std=gnu11"]
        obj = OUT / (src.stem + ".o")
        opts = list(store_flags if src in store_sources else flags)
        if src.parent == HERE or src == fixture or src in store_sources:
            opts += ["-Wall", "-Wextra", "-Werror", "-DDATA_STORE_TEST"]
        if src == shim / "runtime.c":
            opts += [f"-Ddata_mount_{fn}=unused_mount_{fn}" for fn in ("open", "ready", "reason")]
        if src == core / "src/claw_paths.c":
            opts += ["-Dclaw_paths_set=real_paths_set"]
        subprocess.run([*compiler, *opts, "-c", src, "-o", obj], check=True)
        objects.append(obj)
    exe = OUT / "test_mount.exe"
    subprocess.run([cxx, "-pthread", *objects, "-o", exe], check=True)
    return exe


def fixture(image, name):
    data = bytearray(image)
    if name == "blank":
        return b"\xff" * len(image)
    if name == "cfg":
        data[CFG + 32] ^= 1
    if name == "bad_fat":
        data[SECTOR:SECTOR + 3] = bytes(3)  # preserve size fields so real f_mount rejects it
    if name == "bad_bpb":
        struct.pack_into("<H", data, SECTOR + 19, 759)
    for header, label in ((A, "state_a"), (B, "state_b")):
        if name in (label, "both"):
            data[header + 60] ^= 1
        if name == "version":
            struct.pack_into("<I", data, header + 24, 3)
            crc = zlib.crc32(data[header:header + 60], 0xffffffff)
            struct.pack_into("<I", data, header + 60, crc)
        if name == "bad_record" or (name == "mismatched_record" and header == B):
            data[header + 64] ^= 1
    return data


def digest(image):
    return hashlib.sha256(image).hexdigest()


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    exe = compile_host()
    target = OUT / "storage_factory.bin"
    subprocess.run([sys.executable, "-B", factory.__file__, "--output", target], check=True)
    image = target.read_bytes()
    # Match the dedicated factory CLI, including both trusted Wave 4 pairs.
    files = factory.payload(wave4=True)
    if (not files.get("scripts/wake_guard.lua") or
            json.loads(files["skills/wake_guard.json"])["realtime"]["allow_wake_guard"] is not True):
        raise ValueError("missing trusted wake guard")
    if len(image) != 3 * 1024 * 1024 or factory.build(files) != image:
        raise ValueError("factory image size or reproducibility")
    if (files["state/seed.ok"] != b"SEED1\n" or "state/qrp1.ok" in files or
            any(files[f"state/j{i}.bin"] != bytes(SECTOR) for i in range(2))):
        raise ValueError("invalid initial journal or seed markers")
    with (OUT / "expected.bin").open("wb") as stream:
        for path, body in sorted(files.items()):
            if path.startswith("skills/"):
                name = Path(path).stem
                if json.loads(body)["name"] != name or not files[f"scripts/{name}.lua"]:
                    raise ValueError(path)
            stream.write(f"0:/{path}\n".encode() + struct.pack("<I", len(body)) + body)
    report = {"factory": digest(image), "files": sorted(files), "cases": {},
              "scope": "IDF 6.1.1 WL, diskio, FatFs and vfs_fat_bdl with single-threaded simulated NOR",
              "samples": 32, "sector_bytes": SECTOR}
    faults = ("blank", "cfg", "state_a", "state_b", "both", "version", "first_read", "fat_read",
              "unmount", "mutators", "bad_fat", "bad_bpb", "logical_read", "geometry", "bad_record",
              "mismatched_record", "publish", "runtime_read", "close_unmount")

    def execute(name, before, unchanged, section):
        (OUT / "case.bin").write_bytes(before)
        result = subprocess.run([exe, name], cwd=OUT, check=True, stdout=subprocess.PIPE, text=True, timeout=30)
        after = (OUT / ("profile_after.bin" if name.startswith("profile_") else "after.bin")).read_bytes()
        if len(after) != len(image) or ((before == after) != unchanged):
            raise ValueError(f"{name}: unexpected flash changes")
        _, *fields = result.stdout.split()
        metrics = {key: (val if key in ("reason", "store_reason") else int(val))
                   for key, val in (field.split("=") for field in fields)}
        section[name] = dict(metrics, before=digest(before), after=digest(after))
        print(result.stdout.strip(), "unchanged=" + str(before == after))
        return after

    for name in ("factory", *faults, "writable", "wrap", "legacy"):
        execute(name, fixture(image, name), name in faults or name == "factory", report["cases"])

    # Each process receives only the previous process's raw partition. The
    # injected error follows a completed rename, not a physical power cut.
    chain = report["transactions"] = {}
    report["transaction_scope"] = ("Production data_store + txn, pthread RTOS shim, POSIX-to-FatFs adapter, "
                                   "after_backup DATA_IO and fresh-process remounts, no physical power cut")
    current = image
    migrated = None
    for name in ("txn_factory", "txn_edit", "txn_cut", "txn_recover", "txn_delete", "txn_final"):
        current = execute(name, current, name in ("txn_factory", "txn_final"), chain)
        # Compare only after each process has exited. No profile bytes are
        # supplied to a later boot outside of the simulated partition.
        if name != "txn_factory":
            raw = (OUT / "people.json").read_bytes()
            if name == "txn_edit":
                migrated = raw
                profile = json.loads(raw)
                if profile["version"] != "QRP2" or profile["revision"] != "4294967295":
                    raise ValueError("unexpected migrated profile format or revision")
            elif raw != migrated:
                raise ValueError(f"{name}: migrated profile bytes changed")
    lifecycle = report["profile_lifecycle"] = {}
    for name in ("profile_delete", "profile_recreate", "profile_final"):
        current = execute(name, current, name == "profile_final", lifecycle)
        if name == "profile_recreate":
            recreated = (OUT / "recreated.json").read_bytes()
            profile = json.loads(recreated)
            if profile["version"] != "QRP2" or profile["revision"] != "1":
                raise ValueError("unexpected recreated profile format or revision")
        if name == "profile_final" and (OUT / "recreated.json").read_bytes() != recreated:
            raise ValueError("recreated profile bytes changed on reboot")
    if len({(m["j0_cluster"], m["j1_cluster"]) for m in (chain | lifecycle).values()}) != 1:
        raise ValueError("journal allocation changed across transactions")
    (OUT / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"PASS {len(faults)} fault cases, 3 MiB NOR simulation, IDF WL + FatFs + BDL")
    print(f"PASS {len(chain)} store boots including after_backup error recovery")
    print(f"PASS {len(lifecycle)} profile boots including explicit recreation after deletion")


if __name__ == "__main__":
    main()
