# SPDX-License-Identifier: Apache-2.0
"""Exercise the actual command parser and serializer with a memory-only registry."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zlib


HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
MAIN = APP / "main"
BASE = 1 << 53


def crc(data):
    return f"{zlib.crc32(data):08x}"


def info(name, data, rev):
    return dict(name=name, rev=str(rev), source_bytes=len(data), crc32=crc(data))


def scenarios():
    cases = []

    def check(cmd, expected, live=2, epoch=2, cap=8192):
        if isinstance(expected, str):
            expected = dict(error=expected)
        cases.append((f"{live} {epoch} {cap} {cmd}\n", expected))

    def begin(kind, name, data, extra=""):
        check(f"{kind} begin {name} {len(data)} {crc(data)}{extra}", dict(offset=0))

    def chunks(kind, data):
        for pos in range(0, len(data), 1024):
            chunk = data[pos:pos + 1024]
            check(f"{kind} data {pos} {chunk.hex()}", dict(offset=pos + len(chunk)))

    def read(kind, name, data, rev):
        for pos in [*range(0, len(data), 1024), len(data)]:
            chunk = data[pos:pos + 1024]
            check(f"{kind} read {name} {pos} {rev}",
                  dict(info(name, data, rev), offset=pos, data=chunk.hex(), next=pos + len(chunk)))

    def upload(kind, name, data, result, extra=""):
        begin(kind, name, data, extra)
        chunks(kind, data)
        check(f"{kind} commit", result)

    def page(kind, items, rev, cursor=0):
        key = {"lib": "libraries", "script": "scripts", "skill": "skills"}[kind]
        result = {key: [i["name"] for i in items], "items": items, "rev": str(rev), "next": cursor}
        if kind == "script":
            result["selected"] = ""
        return result

    legacy = info("Legacy", b"abc", 1)
    check("lib info Legacy", legacy)
    read("lib", "Legacy", b"abc", 1)
    check("lib info legacy", "invalid_name")
    check("lib read LEGACY 0 1", "invalid_name")
    check("lib begin Legacy 3 352441c2", "invalid_name")
    check("lib delete legacy 1", "invalid_name")
    for kind in ("script", "lib", "skill"):
        check(f"{kind} list", page(kind, [legacy] if kind == "lib" else [], BASE), epoch=0xffffffff)
        check(f"{kind} info missing", "not_found")
        check(f"{kind} abort", dict(aborted=True))
        check(f"{kind} data 0 01", "no_upload")
        check(f"{kind} commit", "no_upload")
        for bad in ("../x", "x/y", "a\\b", "x.lua", "fOo", "CON", "nul", "prn", "aux",
                    "lpt1", "com0", "a" * 33, "a-", "%2f", '"', "名"):
            check(f"{kind} begin {bad} 1 00000000", "invalid_name")
            check(f"{kind} delete {bad} 1", "invalid_name")
            check(f"{kind} info {bad}", "not_found" if bad == "fOo" else "invalid_name")
        for invalid in ("-1", "+1", "1.0", "0x10", "1e2", str(1 << 64), "9" * 50):
            check(f"{kind} begin a {invalid} 00000000", "invalid_length")
            check(f"{kind} begin a 1 00000000 {invalid}", "invalid_rev")
            check(f"{kind} delete a {invalid}", "invalid_rev")
            check(f"{kind} read a {invalid} 1", "invalid_offset")
            check(f"{kind} read a 0 {invalid}", "invalid_rev")
            check(f"{kind} list {invalid}", "invalid_args")
        check(f"{kind} delete a 0", "invalid_rev")
        check(f"{kind} read a 0 0", "invalid_rev")
        check(f"{kind} list 1", "rev_conflict")
        check(f"{kind} list 1 0", "rev_conflict")
        check(f"{kind} begin a 0 00000000", "invalid_length")
        check(f"{kind} begin a {1025 if kind == 'skill' else 12289} 00000000", "entry_too_large")
        for invalid in ("0", "1234567", "123456789", "0x123456", "g0000000"):
            check(f"{kind} begin a 1 {invalid}", "invalid_crc")

    for invalid in ("", " ", " script list", "script list ", "script  list", "script list 0 0 x",
                    "script read a 0", "script info a a", "script delete a", "lib delete a 1 2",
                    "script begin a 1 00000000 skill 1 00000000 0",
                    "lib begin a 1 00000000 0 skill 1 00000000 0",
                    "script begin a 1 00000000 0 skill 1 00000000 0 extra"):
        check(invalid, "invalid_args")
    check("script begin a 1 00000000 0 skill 1025 00000000 0", "entry_too_large")
    check("script begin a 1 00000000 0 skill 1 00000000 -1", "invalid_rev")
    check("script begin a 1 00000000 0 skill 1 0000000g 0", "invalid_crc")
    check("other list", "unknown_command")
    check("script list", "invalid_args", cap=0)
    check("script list", "response_too_large", cap=1)
    check("script begin a 1 00000000", "response_too_large", cap=12)
    check("script list", "stopped", live=3)
    check("script list", "stopped", epoch=0)
    check("script list", "stopped", live=4)
    abc = b"abc"
    for cmd, error in (("script data 1 616263", "invalid_offset"),
                       ("script data -0 616263", "invalid_offset"),
                       ("script data 0 61626", "invalid_chunk"),
                       ("script data 0 6162xz", "invalid_chunk"),
                       ("script data 0 61626364", "invalid_chunk"),
                       ("script commit", "incomplete_upload"),
                       ("lib data 0 616263", "upload_type_mismatch"),
                       ("skill commit", "upload_type_mismatch"),
                       ("script list", "upload_in_progress"),
                       ("script begin a 1 00000000", "upload_in_progress"),
                       ("script abort", dict(aborted=True))):
        begin("script", "a", abc)
        check(cmd, error)
        check("script commit", "no_upload")
    begin("lib", "a", b"x" * 1025)
    check("lib data 0 " + "78" * 1025, "invalid_chunk")
    begin("script", "a", abc)
    check("script data 0 61", "response_too_large", cap=2)
    begin("script", "a", abc)
    check("script data 0 61", "stopped", live=4, epoch=4)
    check("script commit", "no_upload")
    begin("script", "a", abc)
    chunks("script", abc)
    check("script commit", "stopped", live=3)
    begin("script", "a", abc)
    chunks("script", abc)
    check("script commit", "response_too_large", cap=64)
    check("script info a", "not_found")
    upload("script", "cancel", abc, "stopped")
    check("script info cancel", "not_found")
    for wrong_script, wrong_skill in ((True, False), (False, True)):
        begin("script", "a", abc, f" 0 skill 2 {crc(b'{}')} 0")
        chunks("script", b"xyz" if wrong_script else abc)
        chunks("skill", b"[]" if wrong_skill else b"{}")
        check("script commit", "crc_mismatch")
        check("script info a", "not_found")
    for op, error in (("skill data 0 7b7d", "upload_type_mismatch"),
                      ("script commit", "incomplete_upload")):
        begin("script", "a", abc, " 0 skill 2 a3a6bf43 0")
        check(op, error)

    rev = BASE
    for trial in range(20):
        data = bytes((i + trial) % 256 for i in range(12288))
        manifest = b"{" + b" " * 1022 + b"}"
        expected = rev if trial else 0
        begin("script", "demo_calc", data, f" {expected} skill 1024 {crc(manifest)} {expected}")
        chunks("script", data)
        chunks("skill", manifest)
        rev += 1
        check("script commit", info("demo_calc", data, rev))
        for kind, body in (("script", data), ("skill", manifest)):
            entry = info("demo_calc", body, rev)
            check(f"{kind} info demo_calc", entry)
            check(f"{kind} list", page(kind, [entry], rev))
            read(kind, "demo_calc", body, rev)
            check(f"{kind} read demo_calc 0 {rev-1}", "rev_conflict")
            check(f"{kind} read demo_calc {len(body)+1} {rev}", "invalid_offset")
    check(f"script read demo_calc 0 {rev}", "response_too_large", cap=2050)
    check(f"script read demo_calc 0 {rev}", "response_too_large", cap=2160)
    upload("script", "demo_calc", abc, "rev_conflict")
    upload("script", "demo_calc", abc, "rev_conflict", f" {(1 << 64)-1}")
    begin("script", "demo_calc", abc, f" {rev} skill 3 {crc(abc)} {rev-1}")
    chunks("script", abc)
    chunks("skill", abc)
    check("script commit", "rev_conflict")
    check("script info demo_calc", info("demo_calc", data, rev))
    check(f"script delete demo_calc {rev}", "paired_revision_required")
    check(f"script delete demo_calc {rev} {rev-1}", "rev_conflict")
    check(f"script delete demo_calc {rev} {rev}", "response_too_large", cap=24)
    check(f"script delete demo_calc {rev} {rev}", dict(deleted=True, rev=str(rev + 1)))
    rev += 1
    check("script info demo_calc", "not_found")
    check("skill info demo_calc", "not_found")

    entries = [legacy]
    for i in range(12):
        name = f"lib_{i:028d}"
        rev += 1
        entries.append(info(name, abc, rev))
        upload("lib", name, abc, entries[-1])
    check("lib list", page("lib", entries[:12], rev, 12))
    check(f"lib list 12 {rev}", page("lib", entries[12:], rev))
    check(f"lib list 12 {rev-1}", "rev_conflict")
    check(f"lib list 14 {rev}", "invalid_cursor")
    check("lib list", "response_too_large", cap=1024)
    upload("lib", "in_use", abc, info("in_use", abc, rev + 1))
    rev += 1
    check(f"lib delete in_use {rev}", "library_in_use")
    check(f"lib list 12 {rev-1}", "rev_conflict")
    for kind in ("lib", "skill", "script"):
        check(f"{kind} begin tiny 3 352441C2", dict(offset=0))
        check(f"{kind} data 0 61", dict(offset=1))
        check(f"{kind} data 1 6263", dict(offset=3))
        rev += 1
        check(f"{kind} commit", info("tiny", abc, rev))
        read(kind, "tiny", abc, rev)
        check(f"{kind} delete tiny {rev}", dict(deleted=True, rev=str(rev + 1)))
        rev += 1
        check(f"{kind} info tiny", "not_found")
    upload("script", "interrupt", abc, info("interrupt", abc, rev + 1))
    check("script info interrupt", "stopped")
    upload("script", "late_stop", abc, info("late_stop", abc, rev + 2))
    check(f"script delete late_stop {rev+2}", dict(deleted=True, rev=str(rev + 3)))
    return cases


def run(tmp):
    cc = os.getenv("HOST_CC") or shutil.which("gcc") or "D:/msys64/ucrt64/bin/gcc.exe"
    cc = Path(shutil.which(cc) or cc).resolve()
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    includes = [MAIN, APP / "components/qwen_realtime/lua", APP / "components/engine/include",
                APP / "components/skill_registry/include"]
    flags = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wundef", "-O2",
             *(f"-I{p}" for p in includes), MAIN / "realtime_lua_commands.c"]
    subprocess.run([*flags, "-c", "-o", tmp / "compat.o"], cwd=tmp, env=env, check=True)
    exe = tmp / "commands.exe"
    subprocess.run([*flags, "-DS31_WAVE3=1", HERE / "harness.c", "-o", exe],
                   cwd=tmp, env=env, check=True)
    cases = scenarios()
    result = subprocess.run([exe], cwd=tmp, env=env, check=True, timeout=30,
                            input="".join(line for line, _ in cases).encode(), stdout=subprocess.PIPE)
    lines = result.stdout.splitlines()
    if len(lines) != len(cases):
        raise AssertionError(f"{len(lines)} responses for {len(cases)} commands")
    for i, ((cmd, expected), line) in enumerate(zip(cases, lines)):
        if json.loads(line) != expected:
            raise AssertionError(f"#{i} {cmd[:100]!r}: got {line[:200]!r}, expected {str(expected)[:200]}")
    print(f"commands: {len(cases)}/{len(cases)} checks PASS")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s31-commands-") as directory:
        run(Path(directory))
