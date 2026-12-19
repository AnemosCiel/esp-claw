# SPDX-License-Identifier: Apache-2.0
"""Compare the offline CLI with the actual firmware protocol using isolated DATA roots."""
from pathlib import Path
import json
import os
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
APP = ROOT / "application/edge_agent"
LUA = APP / "components/qwen_realtime/lua"
CLI = ROOT / "scripts/s31_lua.py"
sys.dont_write_bytecode = True
api = runpy.run_path(str(CLI))
Client = api["Client"]
serial_command = api["serial_command"]
INFO = b'{"v":1,"request_id":"probe","method":"device.info","params":{}}\n'
DEFAULTS = {(k, "espclaw_" + s) for k in "SL" for s in ("duration", "units", "percent")}
checks = 0


def check(ok, label):
    global checks
    if not ok:
        raise AssertionError(label)
    checks += 1


class Port:
    def __init__(self, process, transport=0):
        self.process = process
        self.transport = transport
        self.now = 0
        self.buffer = bytearray()
        self.exchange("O")

    def exchange(self, op, data=b""):
        header = f"{op} {self.transport} {self.now} {len(data)}\n".encode()
        self.process.stdin.write(header + data)
        self.process.stdin.flush()
        replies = []
        while True:
            line = self.process.stdout.readline()
            if not line:
                raise EOFError("bridge exited")
            if not line.strip():
                return replies
            replies.append(line)

    def write(self, packet):
        size = 20 if self.transport == 2 else len(packet)
        for start in range(0, len(packet), size):
            for line in self.exchange("F", packet[start:start + size]):
                self.buffer.extend(line)
        return len(packet)

    def read(self, size):
        if self.transport == 2:
            size = min(size, 20)
        data = bytes(self.buffer[:size])
        del self.buffer[:size]
        return data


def rejected(code, fn, *args):
    try:
        fn(*args)
    except api["DeviceError"] as exc:
        check(str(exc) == code, (args, exc))
    else:
        raise AssertionError(f"expected {code}")


def protocol(port):
    check(not port.exchange("D", INFO), "unauthorized")
    port.exchange("O")
    check(not port.exchange("F", INFO[:7]), "partial request")
    replies = port.exchange("F", INFO[7:] + INFO)
    check([json.loads(r)["ok"] for r in replies] == [True, True], "coalesced requests")
    for data, code in [(b"x" * 4097 + b"\n", "REQUEST_TOO_LARGE"),
                       (b'{"v":1,' + INFO[1:], "INVALID_REQUEST")]:
        bad, good = map(json.loads, port.exchange("F", data + INFO))
        check(not bad["ok"] and bad["error"]["code"] == code and good["ok"], code)

    client = Client(port)
    uart = Client(Port(port.process, 1))
    clients = [client, uart] + [Client(Port(port.process, i)) for i in range(2, 5)]
    for link, name in zip(clients, ("USB", "UART", "BLE", "ETHERNET", "WIFI")):
        check("demo" in link.list_files("script")["scripts"], name)
    client._command("script begin broken 1 00000000")
    client._command("script data 0 61")
    rejected("crc_mismatch", client._command, "script commit")
    client._command("script begin partial 1 e8b7be43")
    rejected("no_upload", uart._command, "script data 0 61")
    check(client._command("script data 0 61")["offset"] == 1, "owner retained upload")
    port.now = 10000
    port.exchange("F")
    rejected("no_upload", client._command, "script commit")
    client._command("script begin partial 1 e8b7be43")
    client._command("script data 0 61")
    port.exchange("O")
    rejected("no_upload", Client(port)._command, "script commit")


def edgecraft(port, scripts, directory):
    sys.path.insert(0, directory)
    import ec_client
    import ec_fleet

    class Link:
        def send(self, data):
            port.write(data + b"\n")

        def recv(self, deadline):
            return port.read(8194).rstrip(b"\r\n")

        def close(self):
            pass

    source = b"--" + b"x" * 1022 + b"\n"
    with ec_client.Client(Link()) as client:
        ec_fleet.upload(client.call, "EdgeSmoke", source)
        result = ec_fleet.command(client.call, "script list")
        check("EdgeSmoke" in result["scripts"] and (scripts / "EdgeSmoke.lua").read_bytes() == source,
              "EdgeCraft upload and list")
    print("EdgeCraft CLI interoperability 1025B PASS")


def run(tmp):
    cjson = APP / "managed_components/espressif__cjson/cJSON"
    exe = tmp / "bridge.exe"
    shared_json = APP / "components/s31_json"
    subprocess.run([sys.argv[1], "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread",
                    "-I", shared_json / "include", shared_json / "s31_json.c",
                    "-I", APP / "main", "-I", LUA, "-I", ROOT / ".ci/host",
                    "-I", cjson, HERE / "lua_cli_bridge.c", APP / "main/realtime_control.c",
                    APP / "main/realtime_lua_commands.c", cjson / "cJSON.c",
                    LUA / "qr_script_store.c", "-o", exe], check=True)
    scripts = tmp / "scripts"
    lua = tmp / "lua.exe"
    subprocess.run([sys.argv[1], "-std=c11", "-DLUA_32BITS=1", "-DLUAI_MAXCCALLS=32",
                    APP / "managed_components/espressif__lua/lua/onelua.c",
                    "-lm", "-o", lua], check=True)
    source = ("-- 示例\n" * 104 + "return 42\n").encode()
    library = b"return {}\n" + b" " * 1015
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
        client = Client(port)
        check(api["CHUNK"] == 1024 and min(len(source), len(library)) > 1024, "upload fragmentation")
        ble = Client(Port(p, 2))
        for link, category, body in [(client, "script", source), (ble, "lib", library)]:
            link.upload(category, "demo", body)
            rejected("exists", client.upload, category, "demo", b"return false")
        check((scripts / "demo.lua").read_bytes() == source, "UTF-8 frames and no overwrite")
        check((scripts / "lib/demo/init.lua").read_bytes() == library, "library layout")
        protocol(port)
        if directory := os.getenv("ESPCLAW_EDGECRAFT_CLI"):
            edgecraft(port, scripts, directory)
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
    for cmd, body in [("script-upload", source), ("lib-upload", library)]:
        file.write_bytes(body)
        check(json.loads(cli(cmd, "demo", file)[0])["result"]["source_bytes"] == len(body), cmd)
    offline = data / "scripts"
    def contents(root):
        return {p.relative_to(root): p.read_bytes() for p in root.rglob("*.lua")}

    usb = contents(scripts)
    if os.getenv("ESPCLAW_EDGECRAFT_CLI"):
        usb.pop(Path("EdgeSmoke.lua"))
    check(contents(offline) == usb, "offline and USB contents")
    (offline / "espclaw_units.lua").unlink()
    custom = offline / "espclaw_percent.lua"
    custom.write_bytes(source)
    check({"S demo", "L demo"} <= set(cli("list")), "offline list")
    check(custom.read_bytes() == source, "existing default overwritten")
    check((offline / "espclaw_units.lua").read_bytes() == usb[Path("espclaw_units.lua")], "reseed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=ROOT / ".ci/host", prefix="lua-cli-") as directory:
        run(Path(directory).resolve())
    print(f"lua_cli: {checks}/{checks} checks PASS")
