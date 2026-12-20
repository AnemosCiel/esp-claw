# SPDX-License-Identifier: Apache-2.0
"""Compile the real firmware layers against the Wave 2 Host ports in a private directory."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
WAVE2 = ROOT / "tests/s31_wave2"
MOUNT = WAVE2 / "mount"
APP = ROOT / "application/edge_agent"
MAIN = APP / "main"
COMP = APP / "components"
CORE = ROOT / "components/claw_modules/claw_core"
STORE = COMP / "data_store"
QR = COMP / "qwen_realtime"
ENGINE = COMP / "engine"
REGISTRY = COMP / "skill_registry"
CTRL = COMP / "control_plane"
LUA = APP / "managed_components/espressif__lua/lua"
CJSON = APP / "managed_components/espressif__cjson/cJSON"
PROFILE = ROOT / "tests/qwen_realtime/profile_mocks"
SHIM = WAVE2 / "store/mocks"


def includes(*paths):
    return [f"-I{path}" for path in paths]


def build_host(tmp, idf):
    cc = os.getenv("HOST_CC") or ("D:/msys64/ucrt64/bin/gcc.exe" if os.name == "nt" else "gcc")
    gcc = Path(shutil.which(cc) or cc).resolve(strict=True)
    cxx = gcc.with_name(gcc.name.replace("gcc", "g++"))
    env = dict(os.environ, PATH=str(gcc.parent) + os.pathsep + os.environ["PATH"])

    def run(*cmd):
        subprocess.run(cmd, check=True, cwd=tmp, env=env)

    # Keep IDF port declarations local. The application uses the independent
    # pthread, diagnostic and hardware shims from the Wave 2 runtime suite.
    mock = tmp / "include"
    for name in ("esp_log esp_random esp_rom_crc esp_err sys/lock sdkconfig sys/param "
                 "freertos/FreeRTOS freertos/semphr esp_check esp_compiler esp_flash esp_partition").split():
        header = mock / (name + ".h")
        header.parent.mkdir(exist_ok=True, parents=True)
        header.touch()
    port = ["-include", MOUNT / "host_port.h", *includes(
        mock, MOUNT, STORE, STORE / "include", STORE / "mount", CORE / "include",
        idf / "esp_common/include", idf / "esp_blockdev/include", idf / "wear_levelling/include",
        idf / "wear_levelling/private_include", idf / "fatfs/src", idf / "fatfs/diskio")]
    c = [gcc, "-std=gnu11", "-O1", "-c"]
    run(cxx, "-std=gnu++17", "-O1", "-c", *port, *(idf / "wear_levelling" / (f + ".cpp") for f in
        ("WL_Flash", "Partition", "wear_levelling", "BDL_Access", "wl_blockdev", "crc32")))
    run(*c, *port, "-include", HERE / "fat_clock.h", idf / "fatfs/diskio/diskio.c")
    run(*c, *port, *(idf / "fatfs" / (f + ".c") for f in
        ("src/ff", "src/ffunicode", "diskio/diskio_bdl", "diskio/diskio_wl", "vfs/vfs_fat_bdl")))

    strict = [*c, "-Wall", "-Wextra", "-Werror"]
    run(*strict, *port, "-DDATA_STORE_TEST", HERE / "nor.c", MOUNT / "txn_port.c")
    data = [*strict, "-DDATA_STORE_TEST", "-pthread", *includes(
        STORE, STORE / "include", CORE / "include", SHIM, QR / "config", COMP / "s31_json/include",
        CJSON, PROFILE)]
    run(*data, STORE / "data_store.c", STORE / "txn/txn.c", STORE / "txn/catalog.c", STORE / "kv/kv.c",
        QR / "config/qr_profile.c", QR / "config/qr_profile_nvs.c", COMP / "s31_json/s31_json.c",
        CJSON / "cJSON.c")
    run(*data, "-Dclaw_paths_set=real_paths_set", CORE / "src/claw_paths.c")
    run(*data, *(f"-Ddata_mount_{fn}=unused_mount_{fn}" for fn in ("open", "ready", "reason")),
        SHIM / "runtime.c")
    # Only the renamed Wave 2 main needs the profile fixture. Boot always
    # sees a fresh, absent legacy NVS namespace through bridge.c.
    run(*data, "-Dnvs_open=wave2_nvs_open", MOUNT / "profile_case.c")

    run(sys.executable, "-B", QR / "lua/pack_skills.py", QR / "lua/skills", tmp / "qr_skill_bundle.h")
    units = runpy.run_path(str(WAVE2 / "runtime/run.py"))["LUA_UNITS"]
    lua = ["-DLUA_32BITS=1", "-DLUAI_MAXCCALLS=32", "-I", LUA]
    run(*c, *lua, "-Wno-unused-function", *(LUA / f"{unit}.c" for unit in units))
    app = [*strict, *lua, "-pthread", "-DENGINE_HOST_TEST=1", "-DQR_SCRIPT_DATA_STORE=1",
           "-DS31_WAVE3=1", *includes(
               WAVE2 / "runtime", tmp, WAVE2 / "seed/mocks", PROFILE, ROOT / "tests/qwen_realtime/config_mocks",
               CORE / "include", MAIN, ENGINE, ENGINE / "include", STORE / "include", STORE / "mount",
               QR / "lua", QR / "config", QR / "include", CJSON, COMP / "s31_json/include",
               REGISTRY / "include", CTRL / "include")]
    run(*app, HERE / "bridge.c", MAIN / "s31_runtime.c", MAIN / "realtime_control.c",
        MAIN / "realtime_control_platform.c", MAIN / "realtime_lua_commands.c", MAIN / "realtime_lua_cli.c",
        QR / "lua/qr_script_store.c", QR / "lua/qr_lua.c", QR / "lua/qr_skills.c",
        REGISTRY / "skill_registry.c", REGISTRY / "manifest.c", CTRL / "wire/ctrl_wire.c",
        CTRL / "usb/ctrl_link.c", CTRL / "diag/ctrl_diag.c", *sorted(ENGINE.glob("*/*.c")))
    exe = tmp / "bridge.exe"
    run(cxx, "-pthread", *sorted(tmp.glob("*.o")), "-lm", "-o", exe)
    return exe, env
