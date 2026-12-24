# SPDX-License-Identifier: Apache-2.0
"""Explicit first-install image only. No flashing or firmware build integration."""

import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
LUA = ROOT / "application/edge_agent/components/qwen_realtime/lua"
SIZE = 3 * 1024 * 1024
SECTOR = 4096


def idf_root():
    path = Path(os.environ.get("IDF_PATH", Path(os.environ.get("LOCALAPPDATA", ".")) / "EdgeCraft/idf611"))
    version = (path / "components/esp_common/include/esp_idf_version.h").read_text(encoding="utf-8")
    if re.findall(r"#define ESP_IDF_VERSION_(?:MAJOR|MINOR|PATCH)\s+(\d+)", version) != ["6", "1", "1"]:
        raise ValueError("S31 factory layout requires ESP-IDF 6.1.1")
    return path.resolve()


def payload(*, wave4=False):
    sys.path.insert(0, str(LUA))
    from pack_skills import seed_files

    files = seed_files(wave4=wave4)
    files.update({"state/j0.bin": bytes(SECTOR), "state/j1.bin": bytes(SECTOR), "state/seed.ok": b"SEED1\n"})
    return files


def build(files):
    sys.path.insert(0, str(idf_root() / "components/fatfs"))
    from wl_fatfsgen import WLFATFS

    volume = WLFATFS(size=SIZE, sector_size=SECTOR, sectors_per_cluster=1, fat_tables_cnt=2,
                     root_entry_count=512, long_names_enabled=True, use_default_datetime=True,
                     device_id=0x53333102)
    fat = volume.plain_fatfs
    created = set()
    for name, data in sorted(files.items()):
        # IDF requires uppercase 8.3 inputs, then emits lowercase NTRes/LFN.
        path = PurePosixPath(name.upper())
        for directory in reversed(path.parents[:-1]):
            if directory not in created:
                fat.create_directory(directory.name, list(directory.parent.parts))
                created.add(directory)
        fat.create_file(path.stem, path.suffix[1:], list(path.parent.parts))
        fat.write_content(list(path.parts), data)
    fat.duplicate_fat()
    # IDF randomizes the FAT12 volume serial independently of the WL device ID.
    fat.state.binary_image[39:43] = b"S31F"
    volume.init_wl()
    image = bytes(volume.fatfs_binary_image)
    if len(image) != SIZE or volume.plain_fat_sectors != 758:
        raise ValueError("Unexpected S31 WL geometry")
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    target = args.output
    if target.name != "storage_factory.bin":
        parser.error("first-install output must be named storage_factory.bin")
    files = payload(wave4=True)
    image = build(files)
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as temp:
        tmp = Path(temp) / target.name
        tmp.write_bytes(image)
        tmp.replace(target)
    print(f"FACTORY ONLY {target} bytes={len(image)} files={len(files)} sha256={hashlib.sha256(image).hexdigest()}")


if __name__ == "__main__":
    main()
