"""Incremental ESP32-S31 voice firmware build. No flashing."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import zlib

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "application/edge_agent"
BUILD = ROOT / ".ci/build-rt"
IDF = Path(os.getenv("IDF_PATH") or Path(os.environ["LOCALAPPDATA"]) / "EdgeCraft/idf611")
TOOLS = Path(os.getenv("IDF_TOOLS_PATH") or "C:/Espressif/tools")
SLOT = 5 * 1024 * 1024


def check_sophia(app):
    packed = (BUILD / "esp-idf/qwen_realtime/qr_mn7.z").read_bytes()
    if packed not in app.read_bytes():
        sys.exit("S31 wake model missing from APP")
    raw = zlib.decompress(packed[8:])
    # ESP-SR stores a 32-byte model name and file count, then 40-byte file entries.
    header = struct.pack("<32sI", b"wn10_sophia", 2)
    offset = raw.find(header)
    if offset < 0:
        sys.exit("Expected two files in wn10_sophia")
    files = struct.unpack_from("<32s8x32s", raw, offset + len(header))
    if {name.rstrip(b"\0") for name in files} != {b"wn10_data", b"_MODEL_INFO_"}:
        sys.exit("Invalid wn10_sophia filenames")


def main():
    paths = [
        Path(sys.executable).parent, IDF / "tools",
        TOOLS / "ccache/4.12.1/ccache-4.12.1-windows-x86_64",
        TOOLS / "riscv32-esp-elf/esp-15.2.0_20251204/riscv32-esp-elf/bin",
        TOOLS / "cmake/4.0.3/bin", TOOLS / "ninja/1.12.1",
        TOOLS / "esp32ulp-elf/2.38_20240113/esp32ulp-elf/bin",
    ]
    env = dict(os.environ, IDF_PATH=IDF.as_posix(), IDF_TARGET="esp32s31",
               IDF_VERSION="6.1.1", ESP_IDF_VERSION="6.1.1",
               IDF_TOOLS_PATH=TOOLS.as_posix(), IDF_CCACHE_ENABLE="1",
               IDF_PYTHON_ENV_PATH=str(Path(sys.executable).parent.parent),
               ESP_ROM_ELF_DIR=(TOOLS / "esp-rom-elfs/20241011").as_posix(),
               PATH=os.pathsep.join(map(str, [*paths, os.environ["PATH"]])),
               PYTHONUTF8="1", PYTHONDONTWRITEBYTECODE="1")
    env.pop("CCACHE_DISABLE", None)
    env.setdefault("IDF_COMPONENT_STORAGE_URL", "https://components-file.espressif.cn")
    board = APP / "components/gen_bmgr_codes/board_manager.defaults"
    idf = [sys.executable, IDF / "tools/idf.py"]
    bmgr = ROOT / ".ci/bmgr"
    if bmgr.is_dir():
        env["PYTHONPATH"] = str(bmgr)
    if not board.is_file():
        subprocess.run([*idf, "bmgr", "-c", "./boards", "-b", "esp32_s31_coreboard1"],
                       cwd=APP, env=env, check=True)
    env["SDKCONFIG_DEFAULTS"] = f"{APP.as_posix()}/sdkconfig.defaults;{board.as_posix()}"
    result = subprocess.run([*idf, "--ccache", "-B", BUILD, "-D",
                             f"SDKCONFIG={BUILD.as_posix()}/sdkconfig", "build"],
                            cwd=APP, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        sys.stdout.buffer.write(result.stdout)
        return result.returncode
    app = BUILD / "edge_agent.bin"
    check_sophia(app)
    size = app.stat().st_size
    print(f"{app}  {size:,} B  OTA {size / SLOT:.4%}")
    if size > SLOT * 0.95:
        sys.exit("S31 OTA exceeds 95%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
