# SPDX-License-Identifier: Apache-2.0
"""Exercise the production playback worker with a synchronous fake I2S driver."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
QR = HERE.parents[2] / "application/edge_agent/components/qwen_realtime"
AUDIO = QR / "audio"
SR = QR.parents[1] / "managed_components/espressif__esp-sr"


def main():
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or "D:/msys64/ucrt64/bin/gcc.exe"
    gcc = Path(shutil.which(cc) or cc).resolve(strict=True)
    env = dict(os.environ, PATH=str(gcc.parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="audio4-") as tmp:
        out = Path(tmp)
        for name in ("esp_err.h", "esp_afe_aec.h", "esp_check.h", "esp_heap_caps.h", "esp_timer.h",
                     "driver/i2c_master.h", "driver/i2s_std.h", "esp_codec_dev_defaults.h",
                     "freertos/FreeRTOS.h", "freertos/task.h", "freertos/semphr.h", "sdkconfig.h",
                     "freertos/idf_additions.h", "model_path.h", "zlib.h"):
            path = out / name
            path.parent.mkdir(exist_ok=True)
            path.touch()
        flags = [gcc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-DS31_WAVE4=1",
                 "-I", out, "-I", AUDIO, "-I", QR, "-I", QR / "include", "-I", QR / "config"]
        # Discard unreferenced capture, allocation and network entry points.
        subprocess.run([*flags, "-fwhole-program", "-c", HERE / "test.c", "-o", out / "test.o"],
                       check=True, env=env, cwd=out)
        subprocess.run([*flags, "-I", SR / "include/esp32s31", "-I", SR / "src/include",
                        "-fwhole-program", "-c", HERE / "test_wake.c", "-o", out / "wake.o"],
                       check=True, env=env, cwd=out)
        exe = out / "audio4.exe"
        subprocess.run([*flags, out / "test.o", out / "wake.o", AUDIO / "qr_audio_dsp.c", AUDIO / "qr_ack.c",
                        AUDIO / "qr_adpcm.c", AUDIO / "qr_cache.c", QR / "config/qr_profile.c",
                        "-o", exe], check=True, env=env, cwd=out)
        subprocess.run([exe], check=True, env=env, cwd=out)


if __name__ == "__main__":
    main()
