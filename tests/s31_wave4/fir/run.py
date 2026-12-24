# SPDX-License-Identifier: Apache-2.0
"""Host regression for S31 greeting capture, FIR and PCM16 cache."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "application/edge_agent"
QR = APP / "components/qwen_realtime"
AUDIO = QR / "audio"
NET = QR / "net"
JSON = APP / "managed_components/espressif__cjson/cJSON"


def main():
    cc = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a native C11 compiler")
    with tempfile.TemporaryDirectory(prefix="s31-fir4-") as tmp:
        out = Path(tmp)
        env = dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ["PATH"],
                   TMP=tmp, TEMP=tmp, TMPDIR=tmp)
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                 *(f"-I{p}" for p in (AUDIO, QR / "config", NET, JSON, out)),
                 AUDIO / "qr_cache.c", AUDIO / "qr_adpcm.c", QR / "config/qr_profile.c"]

        def check(name, *args):
            exe = out / (name + ".exe")
            subprocess.run([*flags, *args, "-lm", "-o", exe], cwd=out, env=env, check=True, timeout=90)
            subprocess.run([exe], cwd=out, env=env, check=True, timeout=30)

        legacy = ROOT / "tests/qwen_realtime/test_cache.c"
        check("old", legacy)
        check("off", "-DS31_WAVE4=0", legacy)
        wave = ["-DS31_WAVE4=1", AUDIO / "qr_audio_dsp.c"]
        check("on", *wave, legacy)
        # Compile the actual prefetch path up to its early return. The rest
        # of qr_net.c is foreground playback and requires the IDF runtime.
        source = (NET / "qr_net.c").read_text(encoding="utf-8")
        begin = source.index("static void audio_delta(")
        end = source.index("if (silent) return;", begin) + len("if (silent) return;")
        (out / "silent.inc").write_text(source[begin:end] + "\n    (void)arrival_us;\n}\n",
                                        encoding="utf-8")
        check("fir4", *wave, HERE / "test_fir.c", NET / "qr_greeting.c", JSON / "cJSON.c")


if __name__ == "__main__":
    main()
