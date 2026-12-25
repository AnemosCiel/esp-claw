# SPDX-License-Identifier: Apache-2.0
"""Give the S31 linker function granularity for ESP-SR's monolithic assembly."""

import hashlib
from pathlib import Path
import subprocess
import sys

from elftools.elf.elffile import ELFFile


# This SDK object contains only local PC-relative branches and loops, all
# confined to their own entry. Recheck that invariant on any SDK change.
MEMBER = "dl_esp32p4_sr_s8_unaligned_conv2d.S.obj"
OBJECT_SHA256 = "f0985a05ba6f0c586ade09772eac89d2b8cf8273a1170f6fedabfb262da7fba8"
TEXT_SHA256 = "c503ee2feeb86152395dfc9bc0b5db39055a012ffebcb99b0ad88b9b92376f9e"


def split(ar: str, ld: str, archive: str, dst: Path) -> None:
    # Never edit the managed archive. Let the target linker resolve all local
    # relocations (including vendor loop offsets) before separating functions.
    subprocess.run([ar, "x", archive, MEMBER], cwd=dst.parent, check=True)
    obj = dst.parent / MEMBER
    if hashlib.sha256(obj.read_bytes()).hexdigest() != OBJECT_SHA256:
        raise ValueError("Review ESP-SR S31 function boundaries for this SDK")
    linked = dst.with_suffix(".elf")
    subprocess.run([ld, "-e", "dl_esp32p4_sr_cfg_round", "-Ttext=0x10000",
                    "-o", str(linked), str(obj)], check=True)
    with linked.open("rb") as stream:
        elf = ELFFile(stream)
        text = elf.get_section_by_name(".text")
        if hashlib.sha256(text.data()).hexdigest() != TEXT_SHA256:
            raise ValueError("ESP-SR code differs from the original S31 link")
        entries = sorted((s["st_value"] - text["sh_addr"], s.name)
                         for s in elf.get_section_by_name(".symtab").iter_symbols()
                         if s.name.startswith("dl_esp32p4_sr_") and s["st_info"]["bind"] == "STB_GLOBAL")
        # Preserve every exported function and its original 4-byte phase.
        # --gc-sections chooses the reachable ones. No substitute kernels.
        rows = [".option norelax"]
        for (pos, name), (end, _) in zip(entries, entries[1:] + [(text["sh_size"], "")]):
            rows.extend([f'.section .text.{name},"ax",@progbits', ".balign 4", ".2byte 1" if pos % 4 else "",
                         f".globl {name}", f".type {name},@function", f"{name}:",
                         f'.incbin "{linked.as_posix()}", {text["sh_offset"] + pos}, {end - pos}',
                         f".size {name}, .-{name}"])
    dst.write_text("\n".join(rows) + "\n", encoding="utf-8")


if __name__ == "__main__":
    split(*sys.argv[1:4], Path(sys.argv[4]))
