# SPDX-License-Identifier: Apache-2.0
"""Link only the Wave 3 storage stack and Wave 4 profile/volume clients."""
import os
from pathlib import Path
import shutil
import subprocess

from host_build import (CJSON, COMP, CORE, HERE as E2E, MOUNT, PROFILE, QR,
                        ROOT, SHIM, STORE, includes)

HERE = Path(__file__).resolve().parent


def build_host(tmp, idf):
    cc = os.getenv("HOST_CC") or ("D:/msys64/ucrt64/bin/gcc.exe" if os.name == "nt" else "gcc")
    gcc = Path(shutil.which(cc) or cc).resolve(strict=True)
    cxx = gcc.with_name(gcc.name.replace("gcc", "g++"))
    env = dict(os.environ, PATH=str(gcc.parent) + os.pathsep + os.environ["PATH"])

    def run(*cmd):
        subprocess.run(cmd, check=True, cwd=tmp, env=env, timeout=120)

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
    run(*c, *port, "-include", E2E / "fat_clock.h", idf / "fatfs/diskio/diskio.c")
    run(*c, *port, *(idf / "fatfs" / (f + ".c") for f in
        ("src/ff", "src/ffunicode", "diskio/diskio_bdl", "diskio/diskio_wl", "vfs/vfs_fat_bdl")))

    strict = [*c, "-Wall", "-Wextra", "-Werror", "-DDATA_STORE_TEST", "-DS31_WAVE4=1",
              "-DS31_WAVE3=1", "-DCONFIG_QWEN_REALTIME_ONLY=1", "-DCONFIG_QWEN_REALTIME=1",
              "-DQR_SCRIPT_SKILLS=1", "-DQR_SCRIPT_DATA_STORE=1"]
    # Keep the original NOR implementation. Only replace its Wave 2 fault selector.
    run(*strict, *port, "-Ddata_test_cut=unused_wave2_cut", E2E / "nor.c")
    run(*strict, *port, MOUNT / "txn_port.c")
    shared = includes(QR / "config", COMP / "s31_json/include", CJSON)
    data = [*strict, "-pthread", *includes(STORE, STORE / "include", CORE / "include", SHIM, PROFILE), *shared]
    run(*data, STORE / "data_store.c", STORE / "txn/txn.c", STORE / "txn/catalog.c", STORE / "kv/kv.c",
        *(QR / "config" / (name + ".c") for name in ("qr_profile", "qr_profile_nvs", "qr_memory", "qr_volume")),
        COMP / "s31_json/s31_json.c", CJSON / "cJSON.c", HERE / "probe.c")
    run(*data, "-Dclaw_paths_set=real_paths_set", CORE / "src/claw_paths.c")
    run(*data, *(f"-Ddata_mount_{fn}=unused_mount_{fn}" for fn in ("open", "ready", "reason")),
        SHIM / "runtime.c")
    run(*data, "-Dnvs_open=wave2_nvs_open", MOUNT / "profile_case.c")
    # Retain the real handler, discard unrelated network/config routes in this TU.
    run(*strict, "-fwhole-program", "-DESP_PLATFORM", *shared, *includes(
        ROOT / "tests/qwen_realtime/config_mocks", COMP / "app_config/include", QR / "include",
        COMP / "http_server"), HERE / "web.c")
    exe = tmp / "integration4.exe"
    run(cxx, "-pthread", *sorted(tmp.glob("*.o")), "-lm", "-o", exe)
    return exe, env
