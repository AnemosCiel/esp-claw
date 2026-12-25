# SPDX-License-Identifier: Apache-2.0
"""Generate an immutable Qwen function catalog and its matching Lua dispatch table."""

import argparse
import json
import re
import stat
from pathlib import Path


# Only these repository files may be bound to skills. Never scan an uploaded
# script directory or resolve module names from a model or a runtime file.
DEFAULT_SCRIPTS = {
    "duration": "espclaw_duration",
    "unit_convert": "espclaw_units",
    "percentage": "espclaw_percent",
}
SCRIPTS_ROOT = Path(__file__).resolve().parents[3] / "fatfs_image" / "storage" / "scripts"
SKILLS_ROOT = Path(__file__).resolve().with_name("skills")
WAVE4_ONLY = frozenset(("local_weather", "wake_guard"))
BUILTINS = frozenset((*DEFAULT_SCRIPTS, "device_status", "light_scene", "local_time", *WAVE4_ONLY))


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check_path(path, *, directory=False):
    info = path.lstat()
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    reparse = getattr(info, "st_file_attributes", 0) & getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    require(kind(info.st_mode) and not reparse and (directory or info.st_nlink == 1),
            f"unexpected file type or link: {path}")


def read_text(path, limit):
    check_path(path)
    with path.open("rb") as stream:
        data = stream.read(limit + 1)
    require(0 < len(data) <= limit and b"\0" not in data, f"invalid size or NUL: {path}")
    return data.decode("utf-8").replace("\r\n", "\n")


def lua_text(path):
    source = read_text(path, 4096)
    require(source.strip() and not source.startswith(("\x1b", "\ufeff")), "expected Lua text")
    return source


def default_files():
    files = {}
    for directory in (SCRIPTS_ROOT.parent.parent, SCRIPTS_ROOT.parent, SCRIPTS_ROOT, SCRIPTS_ROOT / "lib"):
        check_path(directory, directory=True)
    for module in DEFAULT_SCRIPTS.values():
        check_path(SCRIPTS_ROOT / "lib" / module, directory=True)
        for name in (f"lib/{module}/init.lua", f"{module}.lua"):
            files[name] = lua_text(SCRIPTS_ROOT / name)
    return files


def inline_default(module, files):
    # Bind one exact, statically declared module without enabling require in
    # the device VM. Its hook and memory limits cover both library and script.
    entry, _, body = files[f"{module}.lua"].partition("\n")
    symbol = module.removeprefix("espclaw_")
    require(entry == f'local {symbol} = require("lib.{module}")', "unexpected library declaration")
    library = files[f"lib/{module}/init.lua"]
    require(not re.search(r"\brequire\b", body + "\n" + library), "unexpected nested dependency")
    source = f"local {symbol} = (function()\n{library}\nend)()\n{body}"
    require(len(source.encode()) <= 4096, "script with library exceeds Lua source budget")
    return source


def unique_object(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON key")
    return obj


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False)


def literal(text):
    # Emit ASCII C source regardless of host compiler code page. Three octal
    # digits avoid consuming subsequent characters from arbitrary Lua text.
    return '"' + "".join(chr(c) if 32 <= c <= 126 and c not in b'"\\?'
                         else f"\\{c:03o}" for c in text.encode()) + '"'


def identifier(value):
    return isinstance(value, str) and re.fullmatch(r"[a-z][a-z0-9_]{0,31}", value)


def description(text):
    require(isinstance(text, str) and text.strip() and text.isprintable()
            and len(text.encode()) <= 240, "invalid description")


def parameter(name, spec, required):
    require(identifier(name) and isinstance(spec, dict), "invalid parameter")
    fields = set(spec) - {"description"}
    if "description" in spec:
        description(spec["description"])
    kind = spec.get("type")
    choices = "NULL"
    if kind == "integer":
        require(fields == {"type", "minimum", "maximum"}, "need integer bounds")
        low, high = spec["minimum"], spec["maximum"]
        require(type(low) is int and type(high) is int and -(2**31) <= low <= high < 2**31,
                "invalid integer bounds")
        tag = "QR_LUA_INT"
    elif kind == "string":
        values = spec.get("enum")
        require(fields == {"type", "enum"} and isinstance(values, list)
                and 1 <= len(values) <= 16 and all(map(identifier, values))
                and len(set(values)) == len(values), "invalid string enum")
        low, high = 0, len(values) - 1
        choices = "(const char *const[]){" + ", ".join(map(literal, values)) + "}"
        tag = "QR_LUA_STRING"
    else:
        require(kind == "boolean" and fields == {"type"}, "invalid parameter type")
        tag, low, high = "QR_LUA_BOOL", 0, 1
    return f"{{{literal(name)}, {tag}, {compact(required)}, {low}, {high}, {choices}}}"


def _package(path, files):
    check_path(path, directory=True)
    require(identifier(path.name), "invalid package id")
    module = DEFAULT_SCRIPTS.get(path.name)
    expected = {"SKILL.md"} if module else {"SKILL.md", "scripts"}
    require({p.name for p in path.iterdir()} == expected, "invalid package layout")
    if module:
        # Resolve the skill's logical entry point at build time from the same
        # source as the CLI default. No second copy lives under the skill.
        reference = "{CUR_SKILL_DIR}/scripts/" + module + ".lua"
        source = inline_default(module, files)
    else:
        scripts = path / "scripts"
        check_path(scripts, directory=True)
        require([p.name for p in scripts.iterdir()] == ["main.lua"], "expected only main.lua")
        reference = "{CUR_SKILL_DIR}/scripts/main.lua"
        source = lua_text(scripts / "main.lua")
    doc = read_text(path / "SKILL.md", 8192)
    header, separator, body = doc.partition("\n---\n")
    references = re.findall(r"\{CUR_SKILL_DIR\}[/\\A-Za-z0-9_.-]*", body)
    require(header.startswith("---\n") and separator and
            len(re.findall(r"^ {0,3}#[ \t]+\S.*$", body, re.M)) == 1
            and set(references) == {reference} and ".." not in body,
            "expected JSON frontmatter, one title and local script reference")
    meta = json.loads(header[4:], object_pairs_hook=unique_object)
    require(isinstance(meta, dict) and set(meta) == {"name", "description", "realtime"}
            and meta["name"] == path.name, "invalid skill metadata")
    description(meta["description"])
    rt = meta["realtime"]
    require(isinstance(rt, dict) and set(rt) <= {"allow_light", "allow_wake_guard", "parameters"}
            and type(rt.get("allow_light", False)) is bool, "invalid realtime options")
    if path.name == "wake_guard":
        require(rt.get("allow_wake_guard") is True and not rt.get("allow_light"), "invalid guard grant")
    else:
        require("allow_wake_guard" not in rt, "unexpected guard grant")
    schema = rt.get("parameters")
    require(isinstance(schema, dict) and set(schema) == {
        "type", "properties", "required", "additionalProperties"
    } and schema["type"] == "object" and schema["additionalProperties"] is False,
            "expected closed object schema")
    props, required = schema["properties"], schema["required"]
    require(isinstance(props, dict) and len(props) <= 4 and isinstance(required, list)
            and all(isinstance(key, str) and key in props for key in required)
            and len(required) == len(set(required)), "invalid properties or required keys")
    if path.name == "local_weather":
        # Only the verified Wave 4 registry pair may declare a free city
        # string. This seed never enters the legacy static dispatch table.
        require(set(props) == {"city", "day"} and not required and not rt.get("allow_light")
                and props["city"] == {"type": "string", "maxLength": 48}
                and props["day"] == {"type": "string", "enum": ["today", "tomorrow", "both"]},
                "invalid weather schema")
        params = []
    else:
        params = [parameter(k, v, k in required) for k, v in props.items()]
    require(not module or not rt.get("allow_light"), "calculator cannot control lights")
    item = {"name": "skill_" + path.name, "description": meta["description"]}
    row = (f'    {{.name = {literal(item["name"])}, .source = {literal(source)}, '
           f'.allow_light = {compact(rt.get("allow_light", False))}, .count = {len(props)}')
    if params:
        row += ", .params = {" + ", ".join(params) + "}"
    return item, schema, row + "},", source, header[4:] + "\n"


def package(path, files):
    return _package(path, files)[:3]


def _bundle(root, files, *, wave4=False):
    check_path(root, directory=True)
    paths = sorted(root.iterdir())
    if root.resolve() == SKILLS_ROOT:
        require({path.name for path in paths} == BUILTINS, "unexpected built-in skill set")
    seeds = {f"scripts/{name}": text.encode() for name, text in files.items()}
    require(1 <= len(paths) <= 16, "expected 1..16 skills")
    functions = [{
        "name": "list_skills",
        "description": "用户询问有哪些本地技能时列出名称和用途。",
        "parameters": {"type": "object", "properties": {}, "required": [],
                       "additionalProperties": False},
    }]
    catalog, rows = [], ['    {.name = "list_skills"},']
    for path in paths:
        if path.name in WAVE4_ONLY and not wave4:
            continue
        try:
            item, schema, row, source, metadata = _package(path, files)
        except (ValueError, RecursionError) as exc:
            raise ValueError(f"{path}: {exc}") from exc
        script = f"scripts/{path.name}.lua"
        require(script not in seeds, "duplicate script path")
        seeds[script] = source.encode()
        seeds[f"skills/{path.name}.json"] = metadata.encode()
        if path.name in WAVE4_ONLY:
            continue
        functions.append(dict(item, parameters=schema))
        catalog.append(item)
        rows.append(row)
    tools = "".join("," + compact({"type": "function", "function": f}) for f in functions)
    listing = compact({"ok": True, "skills": catalog})
    require(len(tools.encode()) <= 4096 and len(listing.encode()) < 1536,
            "tools or catalog exceeds wire budget")
    return "\n".join([
        "// Generated by pack_skills.py. Do not edit.",
        f"static const char skill_tools[] = {literal(tools)};",
        f"static const char skill_listing[] = {literal(listing)};",
        "static const skill_t skills[] = {", *rows, "};", "",
    ]), seeds


def generate(root, files=None):
    return _bundle(root, default_files() if files is None else files)[0]


def seed_files(*, wave4=False) -> dict[str, bytes]:
    """Factory DATA-relative files, identical to the firmware's first-boot inputs."""
    return _bundle(SKILLS_ROOT, default_files(), wave4=wave4)[1]


def defaults_header(files, seeds=None):
    wave3 = []
    rows = [f"    {{{literal(name)}, {literal(text)}}}," for name, text in files.items()]
    if seeds is not None:
        # The three calculators are self-contained in the registry. Only the
        # separate CLI examples depend on mutable DATA libraries.
        wave3 = ['#include "skill_registry.h"', "static const skill_builtin_t qr_builtins[] = {"]
        for path, metadata in seeds.items():
            if path.startswith("skills/"):
                stem = Path(path).stem
                source = seeds[f"scripts/{stem}.lua"]
                wave3.append(f"    {{{literal(stem)}, {literal(source.decode())}, "
                             f"{literal(metadata.decode())}}},")
        wave3.extend(["};", "static const qr_default_file_t qr_cli_defaults[][2] = {"])
        for module in DEFAULT_SCRIPTS.values():
            paths = (f"scripts/lib/{module}/init.lua", f"scripts/{module}.lua")
            pair = [f"{{{literal(p)}, {literal(seeds[p].decode())}}}" for p in paths]
            wave3.append("    {" + ", ".join(pair) + "},")
        wave3.append("};")
        data_rows = [f"    {{{literal(name)}, {literal(data.decode())}}}," for name, data in seeds.items()]
        rows = ["#if defined(ESP_PLATFORM) || defined(QR_SCRIPT_DATA_STORE)",
                *data_rows, "#else", *rows, "#endif"]
    return "\n".join([
        "// Generated by pack_skills.py. Do not edit.",
        "#ifndef QR_LUA_DEFAULTS_H",
        "#define QR_LUA_DEFAULTS_H",
        "typedef struct { const char *path; const char *source; } qr_default_file_t;",
        "#if defined(S31_WAVE3) && S31_WAVE3 == 1", *wave3, "#else",
        "static const qr_default_file_t qr_lua_defaults[] = {", *rows, "};",
        "#endif",
        "#endif", "",
    ])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input_dir", type=Path)
    parser.add_argument("output_header", type=Path)
    parser.add_argument("--wave4", action="store_true", help="include the trusted S31 weather and guard pairs")
    cli = parser.parse_args()
    try:
        files = default_files()
        bundle, seeds = _bundle(cli.input_dir, files, wave4=cli.wave4)
        output = cli.output_header
        defaults = output.with_name("qr_lua_defaults.h")
        require(output.resolve() != defaults.resolve(), "duplicate output paths")
        for header in (output, defaults):
            require(cli.input_dir.resolve() not in header.resolve().parents
                    and SCRIPTS_ROOT.resolve() not in header.resolve().parents,
                    "output must be outside skills and scripts")
            if header.exists() or header.is_symlink():
                check_path(header)
        output.parent.mkdir(parents=True, exist_ok=True)
        defaults.write_bytes(defaults_header(files, seeds).encode("ascii"))
        output.write_bytes(bundle.encode("ascii"))
    except (ValueError, OSError, RuntimeError) as error:
        parser.error(str(error))
