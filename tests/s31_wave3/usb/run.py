# SPDX-License-Identifier: Apache-2.0
"""Native USB control on Host. Only the driver, scheduler and business endpoints are fakes."""
import base64
import itertools
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
MAIN = APP / "main"
COMP = APP / "components"
PLANE = COMP / "control_plane"
JSON = COMP / "s31_json"
CJSON = APP / "managed_components/espressif__cjson/cJSON"


def corpus():
    def envelope(raw):
        encoded = base64.b64encode(raw).decode()
        return dict(v=1, request_id="ok", method="fleet.command",
                    params={"parts": [encoded[i:i + 120] for i in range(0, len(encoded), 120)]})

    def case(obj, expected=None):
        return json.dumps(obj, separators=(",", ":")).encode(), expected

    emergency = envelope(b"kill-all")
    for fields in itertools.permutations(emergency.items()):
        yield case(dict(fields), b"kill-all")
    good, _ = case(emergency)
    yield good.replace(b'"v"', br'"\u0076"'), b"kill-all"
    yield good.replace(b"a2ls", br"\u00612ls"), b"kill-all"
    yield good.ljust(4096), b"kill-all"
    yield good.ljust(4097), None
    yield good + b"\x00", None
    yield good + b"{}", None
    yield b"[" + good + b"]", None
    for i in range(len(good)):
        yield good[:i], None
    for key, value in emergency.items():
        yield case({k: v for k, v in emergency.items() if k != key})
        yield case(dict(emergency, **{key: None}))
        duplicate = json.dumps({key: value}).encode()[1:]
        yield good[:-1] + b"," + duplicate, None
    yield good[:-1] + br',"\u0076":1}', None
    yield good.replace(b'"parts"', br'"parts":[],"p\u0061rts"'), None
    for v in [0, 2, -1, 1.0, "1", True, 10**10]:
        yield case(dict(emergency, v=v))
    for key in ["extra", "authorized", "command", "V", "Request_id"]:
        yield case(dict(emergency, **{key: 1}))
    for bad in ["x" * 49, "", " bad", "x\"y", "a\\b", "a\x00b", "中", "A\n"]:
        yield case(dict(emergency, request_id=bad))
    yield case(dict(emergency, request_id="x.:A-0_" + "a" * 41), b"kill-all")
    for method in ["device.info", "FLEET.command", "fleet.command ", "kill-all"]:
        yield case(dict(emergency, method=method))
    for params in [{}, [], {"parts": "a2lsbC1hbGw="}, {"parts": ["a2lsbC1hbGw="], "v": 1}]:
        yield case(dict(emergency, params=params))
    for parts in [[], [""], [None], [1], ["a2ls", "bC1hbGw="], ["a2lsbC1hbGx="],
                  ["a2lsbC1hbGw"], ["a2lsbC1hbGw=="], ["YQ=A"], ["YQ==", "YQ=="],
                  ["a2lsbC1hbGw "], ["YQ==YQ=="], ["YR=="], ["1" * 124],
                  ["x" * 119 + "=", "YQ=="]]:
        yield case(dict(emergency, params={"parts": parts}))
    yield case(envelope(b""))
    for invalid in [b"\0", b"\n", b"\r", b"\xc0\x80", b"\xf5\x80\x80\x80", b"\xed\xa0\x80",
                    b"\xe0\x80\x80", b"\xf0\x80\x80\x80", b"\xf4\x90\x80\x80", b"\xc2", b"\xff"]:
        yield case(envelope(b"kill-all" + invalid))
    for size in [1, 2, 3, 88, 89, 90, 91, 180, 2175, 2176, 2177]:
        raw = b"a" * size
        yield case(envelope(raw), raw if size <= 2176 else None)
    for raw in ["诊断".encode(), b"\xf4\x8f\xbf\xbf", b"all stop", b"kill-all "]:
        yield case(envelope(raw), raw)


def run(tmp):
    compiler = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not compiler:
        raise SystemExit("Set HOST_CC to the full path of a pthread-capable GCC")
    cc = Path(compiler).resolve()
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ["PATH"])
    for name in ("driver/usb_serial_jtag.h", "esp_heap_caps.h", "esp_timer.h",
                 "freertos/task.h", "freertos/idf_additions.h", "sdkconfig.h", "esp_log.h"):
        stub = tmp / name
        stub.parent.mkdir(exist_ok=True, parents=True)
        stub.write_text('#include "mock_board.h"\n', encoding="ascii")
    includes = [tmp, HERE, PLANE / "include", PLANE / "wire", MAIN, COMP / "engine/include",
                COMP / "qwen_realtime/lua", COMP / "qwen_realtime/include", COMP / "data_store/include",
                ROOT / "tests/s31_wave2/seed/mocks", ROOT / "tests/qwen_realtime/config_mocks",
                ROOT / "components/claw_modules/claw_core/include", CJSON, JSON / "include"]
    sources = [HERE / "test_usb.c", MAIN / "realtime_lua_cli.c", MAIN / "realtime_control_platform.c",
               MAIN / "realtime_control.c", PLANE / "wire/ctrl_wire.c", PLANE / "usb/ctrl_link.c",
               PLANE / "diag/ctrl_diag.c", PLANE / "usb/ctrl_usb.c", JSON / "s31_json.c", CJSON / "cJSON.c"]
    exe = tmp / "test_usb.exe"
    opts = dict(cwd=tmp, env=env, timeout=60, check=True)
    subprocess.run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic", "-pthread",
                    "-DQR_SCRIPT_DATA_STORE=1", "-DS31_WAVE3=1", "-DESP_PLATFORM=1",
                    *(f"-I{path}" for path in includes), *sources, "-lm", "-o", exe], **opts)
    count = int(subprocess.run([exe], stdout=subprocess.PIPE, **opts).stdout)
    cases = list(corpus())
    inputs = "".join(raw.hex() + "\n" for raw, _ in cases)
    lines = subprocess.run([exe, "--wire"], input=inputs, stdout=subprocess.PIPE,
                           text=True, **opts).stdout.splitlines()
    if len(lines) != len(cases):
        raise ValueError(f"wire corpus got {len(lines)} of {len(cases)} results")
    for i, (actual, (_, expected)) in enumerate(zip(lines, cases)):
        if actual != ("-" if expected is None else expected.hex()):
            raise ValueError(f"wire corpus case {i} failed")
        count += 1
    print(f"usb: {count}/{count} checks PASS")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="s31-usb-") as folder:
        run(Path(folder))
