#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fit bounded 16 kHz playback EQ from local, mono PCM16 WAV files.

Install numpy, scipy and praat-parselmouth. Put ref.wav and stock/<voice>.wav
in .ci/voice-qa, then run "python scripts/voice_profile.py" to compare voices.
Add "--emit VOICE ..." to regenerate the firmware header for selected presets.
No download, playback, synthesis or upload occurs here.
"""

import argparse
import hashlib
import json
import re
from pathlib import Path

import numpy as np
import parselmouth
import scipy
from scipy.io import wavfile
from scipy.optimize import least_squares
from scipy.signal import sosfilt

ROOT = Path(__file__).resolve().parents[1]
QA = ROOT / ".ci/voice-qa"
HEADER = ROOT / "application/edge_agent/components/qwen_realtime/audio/qr_daniya_profile.h"
RATE, WINDOW, FFT = 16000, 640, 1024
CENTERS = np.array([320, 700, 1450, 2900, 5100])
Q = 0.95
BANDS = np.geomspace(240, 6400, 20)
FREQ = np.fft.rfftfreq(FFT, 1 / RATE)
# Smooth across the harmonic comb, including on high-pitched voices.
WIDTH = np.maximum(145, BANDS * .20)
BANK = np.exp(-.5 * ((FREQ[:, None] - BANDS) / WIDTH) ** 2)
BANK[(FREQ < 100) | (FREQ > 7400)] = 0
BANK /= BANK.sum(axis=0)
GRID = np.linspace(0, RATE / 2, 4097)


def load(path):
    rate, pcm = wavfile.read(path)
    if rate != RATE or pcm.ndim != 1 or pcm.dtype != np.int16 or len(pcm) < RATE:
        raise ValueError(f"{path.name}: expected >=1 s of 16 kHz mono PCM16")
    signal = pcm.astype(float) / 32768
    pitch = parselmouth.Sound(signal, sampling_frequency=RATE).to_pitch_ac(
        time_step=.010, pitch_floor=90, pitch_ceiling=600, voicing_threshold=.55)
    f0 = pitch.selected_array["frequency"]
    starts = np.rint(pitch.xs() * RATE).astype(int) - WINDOW // 2
    voiced = (f0 > 0) & (pitch.selected_array["strength"] >= .70)
    voiced &= (starts >= 0) & (starts + WINDOW <= len(signal))
    starts, f0 = starts[voiced], f0[voiced]
    if not len(starts):
        raise ValueError(f"{path.name}: no voiced frames")
    frames = np.lib.stride_tricks.sliding_window_view(signal, WINDOW)[starts]
    rms = np.std(frames, axis=1)
    keep = (rms >= max(1e-4, np.percentile(rms, 95) * 10 ** (-30 / 20)))
    keep &= np.max(np.abs(frames), axis=1) < .985
    starts, f0 = starts[keep], f0[keep]
    if len(starts) < 50:
        raise ValueError(f"{path.name}: fewer than 50 usable voiced frames")
    summary = {
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "seconds": len(signal) / RATE, "voiced_frames": len(starts),
        "f0_hz": np.percentile(f0, [10, 50, 90]).tolist(),
    }
    return signal, starts, summary


def envelope(signal, starts):
    """Trim per-band outliers after removing the loudness of each frame."""
    windows = np.lib.stride_tricks.sliding_window_view(signal, WINDOW)
    spectra = []
    for chunk in range(0, len(starts), 512):
        frames = windows[starts[chunk:chunk + 512]]
        frames -= frames.mean(axis=1, keepdims=True)
        power = np.abs(np.fft.rfft(frames * np.hanning(WINDOW), FFT)) ** 2
        values = power @ BANK
        db = 10 * np.log10(np.maximum(values / values.max(axis=1, keepdims=True), 1e-7))
        spectra.append(db - db.mean(axis=1, keepdims=True))
    trim = len(starts) // 10
    avg = np.sort(np.vstack(spectra), axis=0)[trim:-trim].mean(axis=0)
    return avg - avg.mean()


def sections(gains):
    """RBJ peaking filters, normalized to a0=1; rows b0,b1,b2,a0,a1,a2."""
    omega = 2 * np.pi * CENTERS / RATE
    alpha, a = np.sin(omega) / (2 * Q), 10 ** (gains / 40)
    middle = -2 * np.cos(omega)
    sos = np.column_stack((1 + alpha*a, middle, 1 - alpha*a,
                           1 + alpha/a, middle, 1 - alpha/a))
    return sos / sos[:, 3:4]


def response(sos, freq):
    z = np.exp(-2j * np.pi * freq / RATE)
    terms = np.vstack((np.ones_like(z), z, z*z))
    return 20 * np.log10(np.abs((sos[:, :3] @ terms) / (sos[:, 3:] @ terms))).sum(axis=0)


def fit(signal, starts, reference):
    before = envelope(signal, starts)
    target = reference - before

    def residual(gains):
        db = response(sections(gains), FREQ) @ BANK
        return np.r_[db - db.mean() - target, .48 * gains, .50 * np.diff(gains)]

    result = least_squares(residual, np.zeros(5), bounds=(-3, [1.5, 3, 3, 3, 1.5]))
    if not result.success:
        raise RuntimeError(result.message)
    initial = float(np.mean(target**2) ** .5)
    # Verify float32 coefficients on a dense frequency grid, then remeasure
    # filtered PCM at the same voiced timestamps. Back off if necessary.
    for scale in [1, .9, .8, .7, .6, .5, .4, .3, .2, .1, 0]:
        # Millidecibel quantization removes unhearable BLAS/solver roundoff
        # before producing the final, bit-reproducible float32 coefficients.
        gains = np.round(scale * result.x, 3)
        sos = sections(gains).astype(np.float32).astype(float)
        if any(np.max(np.abs(np.roots(row[3:]))) >= 1 for row in sos):
            raise RuntimeError("unstable quantized filter")
        db = response(sos, GRID)
        if np.max(abs(db)) > 3.95 or np.max(db[(GRID < 200) | (GRID > 5500)]) > 1.5:
            continue
        filtered = sosfilt(sos, signal)
        after = envelope(filtered, starts)
        final = float(np.mean((after - reference)**2) ** .5)
        if final <= initial + 1e-6:
            return {
                "before_db": initial, "after_db": final,
                "gain_db": gains.tolist(), "response_range_db": [float(db.min()), float(db.max())],
                "peak_dbfs": float(20 * np.log10(np.max(np.abs(filtered)))),
                "sos": np.delete(sos, 3, axis=1).tolist(),
            }
    raise RuntimeError("flat response check failed")


def header(voices, reference, rows, bvid):
    if any(not re.fullmatch(r"[A-Za-z0-9_.-]+", name) for name in voices):
        raise ValueError("use exact firmware voice IDs, not display names")
    quantiles = "/".join(f"{value:.1f}" for value in reference["f0_hz"])
    lines = [
        "// SPDX-License-Identifier: Apache-2.0",
        "#pragma once", "", '#include "qr_audio_dsp.h"', "",
        "// Generated by python scripts/voice_profile.py --emit " + " ".join(voices),
        f"// Reference {bvid}, {reference['seconds']:.1f} s, voiced F0 p10/50/90 {quantiles} Hz.",
        "// 16 kHz RBJ peaking EQ: 320, 700, 1450, 2900, 5100 Hz, Q=0.95.",
        "// Rows: b0, b1, b2, a1, a2 (a0=1). No recordings or pitch shifting.",
        "static const qr_voice_profile_t qr_daniya_profiles[] = {",
    ]
    for name in voices:
        row = rows[name]
        lines.append(f'    {{ .voice = "{name}", .sos = {{')
        for section in row["sos"]:
            lines.append("        { " + ", ".join(f"{v:.9e}f" for v in section) + " },")
        lines.append("    } },")
    lines.append("};")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, default=QA / "ref.wav")
    parser.add_argument("--stock", type=Path, default=QA / "stock")
    parser.add_argument("--report", type=Path, default=QA / "fit.json")
    parser.add_argument("--emit", nargs="+", help="write firmware header for these voice IDs")
    parser.add_argument("--header", type=Path, default=HEADER)
    parser.add_argument("--bvid", default="BV1gYGv6DE9v")
    args = parser.parse_args()
    if not re.fullmatch(r"BV[A-Za-z0-9]{10}", args.bvid):
        parser.error("invalid BVID")
    audio, starts, ref = load(args.reference)
    target = envelope(audio, starts)
    rows = {}
    for file in sorted(args.stock.glob("*.wav"), key=lambda path: path.name):
        audio, starts, row = load(file)
        row.update(fit(audio, starts, target))
        offsets = 12 * np.log2(np.array(row["f0_hz"]) / ref["f0_hz"])
        row["pitch_rmse_semitones"] = float(np.mean(offsets**2) ** .5)
        rows[file.stem] = row
    if not rows:
        parser.error("no candidate WAV files")
    print("Reference F0 p10/p50/p90: %.1f %.1f %.1f Hz" % tuple(ref["f0_hz"]))
    print("Voice                 frames   p10   p50   p90   F0_err(st)  envelope RMSE(dB)    peak(dBFS)")
    for name, row in sorted(rows.items(), key=lambda item: item[1]["pitch_rmse_semitones"]):
        pitches = " ".join(f"{value:5.1f}" for value in row["f0_hz"])
        print(f"{name:22s}{row['voiced_frames']:5}  {pitches}  {row['pitch_rmse_semitones']:8.2f}"
              f"     {row['before_db']:5.2f} -> {row['after_db']:5.2f}         {row['peak_dbfs']:6.2f}")
    report = {
        "source": args.bvid, "reference": ref, "candidates": rows,
        "versions": {"numpy": np.__version__, "scipy": scipy.__version__,
                     "parselmouth": parselmouth.__version__},
    }
    args.report.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    if args.emit:
        if len(set(args.emit)) != len(args.emit) or not set(args.emit).issubset(rows):
            parser.error("select unique, available voice IDs")
        args.header.write_text(header(args.emit, ref, rows, args.bvid), encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
