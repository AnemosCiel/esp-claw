# SPDX-License-Identifier: Apache-2.0
"""Host differential tests against the actual factory packer and cJSON."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unicodedata

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
COMP = APP / "components"
REG = COMP / "skill_registry"
SHARED = COMP / "s31_json"
sys.path.insert(0, str(COMP / "qwen_realtime/lua"))
import pack_skills as pack


def printable_table():
    """Regenerate the C table with run.py --print-table using Python Unicode 14."""
    transitions = [cp for cp in range(1, 0x110000)
                   if chr(cp).isprintable() != chr(cp - 1).isprintable()]
    offsets = [sum(cp < plane << 16 for cp in transitions) for plane in range(18)]
    words = [f"0x{cp & 0xffff:04x}" for cp in transitions]
    lines = [f"// Python str.isprintable(), Unicode {unicodedata.unidata_version}.",
             "static const uint16_t plane_start[] = {",
             "    " + ", ".join(map(str, offsets)), "};",
             "static const uint16_t transitions[] = {"]
    lines.extend("    " + ", ".join(words[i:i + 12]) + "," for i in range(0, len(words), 12))
    return "\n".join(lines + ["};"])


def fixture():
    rows = []

    def case(stem, raw, trusted=False, valid=False):
        expected = "NULL"
        if valid:
            obj = json.loads(raw)
            function = dict(name="skill_" + stem, description=obj["description"],
                            parameters=obj["realtime"]["parameters"])
            expected = pack.literal(pack.compact({"type": "function", "function": function}))
        rows.append(f'check_manifest({pack.literal(stem)}, {pack.literal(raw)}, {int(trusted)}, '
                    f'{expected}, __LINE__);')

    seeds = pack.seed_files()
    builtins = [path for path in seeds if path.startswith("skills/")]
    if len(builtins) != 6:
        raise RuntimeError("expected six real factory manifests")
    for path in builtins:
        stem = Path(path).stem
        raw = seeds[path].decode()
        case(stem, raw, True, True)
        case(stem, raw, False, stem != "light_scene")
        case("alias", raw, True)
        if stem == "light_scene":
            obj = json.loads(raw)
            obj["libs"] = ["plugin"]
            case(stem, pack.compact(obj), True)

    number = dict(type="integer", minimum=-2147483648, maximum=2147483647)
    flag = dict(type="boolean", description='布尔值 "\\')
    choice = dict(type="string", enum=["red", "blue"])
    props = dict(n=number, flag=flag, color=choice, extra=dict(type="boolean"))

    def manifest(name="demo", description='中文 e0 1.0 "quoted" \\', properties=props,
                 required=("n", "color"), **extras):
        schema = dict(type="object", properties=properties, required=required,
                      additionalProperties=False)
        return pack.compact(dict(name=name, description=description,
                                 realtime=dict(parameters=schema), **extras))

    good = manifest(libs=["math", "time", "math", "one"])
    rows.append(f'static const char demo[] = {pack.literal(good)};')
    case("demo", good, valid=True)
    full = good + " " * (1024 - len(good.encode()))
    case("demo", full, valid=True)
    case("demo", full + " ")
    case("demo", good + "\0")
    case("demo", good + "{}")
    case("demo", good.replace("中文", r"\u0000"))
    case("demo", good.replace("中文", r"\ud800"))
    case("demo", good.replace("中文", r"\u4e2d\u6587"), valid=True)
    case("demo", manifest(libs=[]), valid=True)
    case("demo", manifest(libs=["a", "b", "c", "d"]), valid=True)
    case("demo", manifest(description="中" * 80), valid=True)
    case("demo", manifest(properties={k: dict(type="string", enum=[f"v{i}" for i in range(16)],
                                              description="x") for k in "abcd"},
                          required=list("abcd"), libs=list("abcd")), valid=True)
    for text in ["", " ", "中" * 81, "\n", "\x7f", "\u0085", "\u200b", "\u202e", "\ufeff",
                 "\u0378", "\u0600", "\uffff", "\U000e0001", "\U0010ffff", None]:
        case("demo", manifest(description=text))
    case("demo", manifest(description="a~🌞𠀀\U00030000\U000e0100"), valid=True)
    for name in ["a" * 32, "a1_b", "a"]:
        case(name, manifest(name=name), valid=True)
    for name in ["", "a" * 33, "Mixed", "a/b", "../x", r"a\b", "a.b", "a:", "con", "aux",
                 "prn", "nul", "com1", "lpt0", "_x", "0x", "中文", "x\0y"]:
        case(name, manifest(name=name))
        case("demo", manifest(libs=[name]))
    case("espclaw_x", manifest(name="espclaw_x"))
    for libs in [None, {}, "x", [None], [1], ["a"] * 5, [["nested"]]]:
        case("demo", manifest(libs=libs))
    for required in [None, 1, {}, "n", ["n", "n"], [False], ["unknown"], [[]]]:
        case("demo", manifest(required=required))
    for bad in [None, [], {}, 1, "object", dict(type="object"), dict(type="array"),
                dict(type="number"), dict(type="integer"), dict(type="integer", maximum=1),
                dict(number, minimum=True), dict(number, maximum=2147483648),
                dict(number, minimum=-2147483649), dict(number, maximum=-20, minimum=0),
                dict(number, description=""), dict(flag, minimum=0), dict(flag, enum=[]),
                dict(type="string"), dict(choice, enum=[]), dict(choice, enum="x"),
                dict(choice, enum=["x", "x"]), dict(choice, enum=[1]),
                dict(choice, enum=["x"] * 16 + ["y"]), dict(choice, enum=["x/y"]),
                dict(choice, enum=[f"x{i}" for i in range(17)]), dict(choice, extra=0)]:
        case("demo", manifest(properties={"p": bad}, required=[]))
    case("demo", manifest(properties=dict(props, fifth=flag)))
    case("demo", manifest(properties={"_bad": flag}, required=[]))
    case("demo", manifest(allow_light=True))
    for old, new in [
        ('"name":', r'"na\u006de":"demo","name":'),
        ('"n":', r'"\u006e":{},"n":'),
        ('"realtime":{', '"realtime":{"allow_light":true,'),
        ('"realtime":{', '"realtime":{"allow_light":1,'),
        ('"realtime":{', '"realtime":{"allow_gpio":true,'),
        ('"parameters":{', '"parameters":{"extra":0,'),
        ('"additionalProperties":false', '"additionalProperties":true'),
        ('"additionalProperties":false', '"other":false'),
        ('"type":"object"', '"type":"array"'),
        ('"minimum":', '"minimum":1,"minimum":'),
        ('2147483647', '2147483647.00000000001'),
        ('2147483647', '1e0'), ('2147483647', '0.0'), ('2147483647', '1E-400')
    ]:
        if old not in good:
            raise RuntimeError(old)
        case("demo", good.replace(old, new), True)
    return "\n".join(rows) + "\n"


def main():
    if sys.argv[1:] == ["--print-table"]:
        print(printable_table())
        return
    if unicodedata.unidata_version == "14.0.0" and printable_table() not in (
            REG / "manifest.c").read_text(encoding="utf-8"):
        raise RuntimeError("manifest printable table differs from Python Unicode 14.0.0")
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or "D:/msys64/ucrt64/bin/gcc.exe"
    gcc = Path(shutil.which(cc) or cc).resolve(strict=True)
    os.environ["PATH"] = str(gcc.parent) + os.pathsep + os.environ["PATH"]
    cjson = APP / "managed_components/espressif__cjson/cJSON"
    if not (cjson / "cJSON.c").is_file() and os.environ.get("IDF_PATH"):
        cjson = Path(os.environ["IDF_PATH"]) / "components/json/cJSON"
    with tempfile.TemporaryDirectory(prefix="wave3-manifest-") as tmp:
        exe = Path(tmp) / "manifest.exe"
        (Path(tmp) / "cases.inc").write_text(fixture(), encoding="ascii")
        subprocess.run([gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread",
                        "-I", tmp, "-I", REG / "include", "-I", SHARED / "include", "-I", cjson,
                        HERE / "test_manifest.c", REG / "manifest.c", SHARED / "s31_json.c",
                        cjson / "cJSON.c", "-lm", "-o", exe], cwd=tmp, check=True)
        subprocess.run([exe], cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    main()
