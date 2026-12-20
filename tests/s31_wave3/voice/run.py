# SPDX-License-Identifier: Apache-2.0
"""Exercise real DATA, registry, engine and Qwen voice jobs in a private volume."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
COMP = APP / "components"
QR = COMP / "qwen_realtime"
ENGINE = COMP / "engine"
REG = COMP / "skill_registry"
STORE = COMP / "data_store"
CORE = ROOT / "components/claw_modules/claw_core"
MOCKS = ROOT / "tests/s31_wave2/store/mocks"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
LUA = APP / "managed_components/espressif__lua/lua"
UNITS = ("lapi lauxlib lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject "
         "lopcodes lparser lstate lstring ltable ltm lundump lvm lzio").split()


def main():
    cc = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a native C11 compiler with pthread support")
    env = dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="s31-voice3-") as tmp:
        out = Path(tmp)

        def run(*args, timeout=90):
            subprocess.run(args, cwd=out, env=env, check=True, timeout=timeout)

        packer = QR / "lua/pack_skills.py"
        run(sys.executable, "-B", packer, QR / "lua/skills", out / "qr_skill_bundle.h")
        seeds = runpy.run_path(str(packer))["seed_files"]()
        # This pair must be isolated at boot without losing the valid factory pairs.
        seeds.update({"scripts/broken.lua": b"return 'PRIVATE_BODY'", "skills/broken.json": b"{"})
        for rel, data in seeds.items():
            path = out / "volume" / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-DLUA_32BITS=1",
                 "-DLUAI_MAXSTACK=1000000", "-DLUAI_MAXCCALLS=32", f"-I{LUA}"]
        run(*flags, "-Wno-unused-function", "-c", *(LUA / f"{u}.c" for u in UNITS))
        headers = [out, QR, QR / "net", QR / "config", QR / "lua", ENGINE, ENGINE / "include",
                   REG / "include", COMP / "s31_json/include", CJSON, STORE, STORE / "include",
                   MOCKS, CORE / "include"]
        exe = out / "voice3.exe"
        run(*flags, "-Werror", "-pthread", "-DENGINE_HOST_TEST=1", "-DDATA_STORE_TEST",
            "-DQR_SCRIPT_SKILLS=1", "-DS31_WAVE3=1", "-DCONFIG_QWEN_REALTIME_ONLY=1",
            *(f"-I{p}" for p in headers), HERE / "test_voice.c",
            *(QR / "net" / f"qr_{u}.c" for u in ("protocol", "update", "persona", "voice_job")),
            QR / "config/qr_config.c", QR / "config/qr_profile.c",
            QR / "lua/qr_skills.c", QR / "lua/qr_lua.c", REG / "skill_registry.c", REG / "manifest.c",
            *(ENGINE / u for u in ("oneshot/engine_voice.c", "safety/engine_safety.c", "vm/engine_vm.c",
                                    "safety/engine_workers.c", "caps/engine_caps.c", "fleet/engine_fleet.c")),
            *(STORE / u for u in ("data_store.c", "txn/io.c", "txn/txn.c", "txn/catalog.c", "kv/kv.c")),
            MOCKS / "runtime.c", CORE / "src/claw_paths.c", COMP / "s31_json/s31_json.c",
            CJSON / "cJSON.c", *(out / f"{u}.o" for u in UNITS), "-lm", "-o", exe)
        run(exe, timeout=30)


if __name__ == "__main__":
    main()
