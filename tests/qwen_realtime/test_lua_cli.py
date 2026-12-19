# SPDX-License-Identifier: Apache-2.0
"""Compare the offline CLI with the actual firmware protocol using isolated DATA roots."""
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
APP = ROOT / "application/edge_agent"
LUA = APP / "components/qwen_realtime/lua"
CLI = ROOT / "scripts/s31_lua.py"
serial_command = runpy.run_path(str(CLI))["serial_command"]
DEFAULTS = {(k, "espclaw_" + s) for k in "SL" for s in ("duration", "units", "percent")}
checks = 0


def check(ok, label):
    global checks
    if not ok:
        raise AssertionError(label)
    checks += 1


class Port:
    def __init__(self, process):
        self.process = process
        self.lines = []

    def write(self, packet):
        self.process.stdin.write(packet)
        self.process.stdin.flush()
        while True:
            line = self.process.stdout.readline()
            if not line:
                raise EOFError("bridge exited")
            if not line.strip():
                return len(packet)
            self.lines.append(line)

    def readline(self):
        return self.lines.pop(0)


def run(tmp):
    exe = tmp / "bridge.exe"
    subprocess.run([sys.argv[1], "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic",
                    "-I", APP / "main", "-I", LUA, "-I", ROOT / ".ci/host",
                    HERE / "lua_cli_bridge.c", APP / "main/realtime_lua_wire.c",
                    LUA / "qr_script_store.c", "-o", exe], check=True)
    scripts = tmp / "scripts"
    lua = tmp / "lua.exe"
    subprocess.run([sys.argv[1], "-std=c11", "-DLUA_32BITS=1",
                    APP / "managed_components/espressif__lua/lua/onelua.c",
                    "-lm", "-o", lua], check=True)
    source = ("-- 示例\n" * 12 + "return 42\n").encode()
    library = b"return {}\n"
    with subprocess.Popen([exe, scripts], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as p:
        port = Port(p)
        check(set(serial_command(port, "list")) == DEFAULTS, "USB defaults")
        # Run only freshly seeded files, before uploading any custom source.
        paths = "package.path='./?.lua;./?/init.lua'; package.cpath=''"
        for stem, expected in [("duration", "1小时1分钟1秒"), ("units", "77.00华氏度"),
                               ("percent", "折后金额159.20")]:
            output = subprocess.check_output([lua, "-E", "-e", paths, f"espclaw_{stem}.lua"],
                                             cwd=scripts, encoding="utf-8", timeout=5)
            check(output == expected + "\n", f"standalone {stem}")
        serial_command(port, "save-script", "demo", source)
        serial_command(port, "save-lib", "demo", library)
        try:
            serial_command(port, "save-script", "demo", library)
        except OSError as exc:
            check(str(exc) == "exists", "duplicate reason")
        else:
            raise AssertionError("duplicate accepted")
        check((scripts / "demo.lua").read_bytes() == source, "UTF-8 frames and no overwrite")
        check((scripts / "lib/demo/init.lua").read_bytes() == library, "library layout")
        for op, reply in [(b"B S broken", b"NEXT 0"), (b"D 0 61", b"NEXT 1"),
                          (b"E 1 00000000", b"ERR bad_frame"),
                          (b"B S partial", b"NEXT 0"), (b"D 0 61", b"NEXT 1")]:
            port.write(b"@SL1 12345678 " + op + b"\n")
            check(port.readline().strip() == b"@SL1 12345678 " + reply, op)
        p.stdin.close()
        check(p.wait(timeout=5) == 0, "bridge exit")
    check(not any((scripts / name).exists() for name in ("broken.lua", "partial.lua")),
          "bad CRC or incomplete upload persisted")

    data = tmp / "offline"
    data.mkdir()

    def cli(*args):
        return subprocess.check_output([sys.executable, "-B", CLI, "--data-root", data, *args],
                                       text=True, timeout=15).splitlines()

    check(set(cli("list")) == {f"{k} {s}" for k, s in DEFAULTS}, "offline defaults")
    file = tmp / "input.lua"
    for cmd, body in [("save-script", source), ("save-lib", library)]:
        file.write_bytes(body)
        cli(cmd, "demo", file)
    offline = data / "scripts"
    (offline / "espclaw_units.lua").unlink()
    custom = offline / "espclaw_percent.lua"
    custom.write_bytes(source)
    check({"S demo", "L demo"} <= set(cli("list")), "offline list")
    check(custom.read_bytes() == source, "existing default overwritten")
    for path in scripts.rglob("*.lua"):
        if path.name != custom.name:
            check((offline / path.relative_to(scripts)).read_bytes() == path.read_bytes(), path)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT / ".ci/host", prefix="lua-cli-") as directory:
        run(Path(directory).resolve())
    print(f"lua_cli: {checks}/{checks} checks PASS")
