"""Fast R&D ESP32-S31 APP-only flasher to ota_1 (0x520000) + early-exit boot check.

Never touches ota_0, otadata, NVS, SYSTEM, or DATA. Only run after explicit user flash authorization.
"""
import argparse
import json
import re
import ssl
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_APP = ROOT / ".ci/build-rt/edge_agent.bin"
OTA1_OFFSET = "0x520000"
CRASH_PAT = re.compile(r"Guru Meditation|Backtrace:|assert failed|ESP_ERROR_CHECK failed|abort\(\)", re.I)
IP_PAT = re.compile(r"(?:https://|sta ip:|got ip:)\s*(\d+\.\d+\.\d+\.\d+)", re.I)


def flash_app(port: str, baud: int, app: Path) -> float:
    t0 = time.perf_counter()
    cmd = [
        sys.executable, "-m", "esptool",
        "--chip", "esp32s31",
        "--port", port,
        "--baud", str(baud),
        "--before", "default-reset",
        "--after", "hard-reset",
        "write-flash",
        "--flash-mode", "dio",
        "--flash-size", "detect",
        OTA1_OFFSET, str(app),
    ]
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    elapsed = time.perf_counter() - t0
    if res.returncode != 0:
        print(res.stdout)
        sys.exit(res.returncode)
    hash_ok = "Hash of data verified" in res.stdout
    print(f"FLASH_OK port={port} baud={baud} offset={OTA1_OFFSET} bytes={app.stat().st_size} elapsed={elapsed:.1f}s verified={hash_ok}")
    return elapsed


def watch_boot(port: str, max_sec: int) -> dict:
    import serial  # type: ignore

    t0 = time.perf_counter()
    info = {
        "crashes": [],
        "wakenet": False,
        "prefetch": None,
        "ip": None,
        "boots": 0,
    }
    ser = serial.Serial(port, 115200, timeout=0.15)
    try:
        while time.perf_counter() - t0 < max_sec:
            raw = ser.readline()
            if not raw:
                continue
            line = raw.decode("utf-8", "ignore").strip()
            if not line:
                continue
            if "ESP-ROM:" in line or "rst:0x" in line:
                info["boots"] += 1
            if CRASH_PAT.search(line):
                info["crashes"].append(line[:120])
            if "wn10_sophia" in line or "WakeNet" in line:
                info["wakenet"] = True
            if "boot_prefetch=" in line:
                m = re.search(r"boot_prefetch=\S+(?:\s+elapsed_ms=\d+)?", line)
                info["prefetch"] = m.group(0) if m else line
            m_ip = IP_PAT.search(line)
            if m_ip:
                info["ip"] = m_ip.group(1)
            # Early exit as soon as wake model + prefetch + IP are all observed (no wasted sleep)
            if info["wakenet"] and info["prefetch"] and info["ip"]:
                break
    finally:
        ser.close()
    info["watch_s"] = round(time.perf_counter() - t0, 1)
    return info


def check_status(ip: str) -> dict | None:
    ctx = ssl.create_default_context()
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    try:
        with urllib.request.urlopen(f"https://{ip}/api/status", context=ctx, timeout=3) as r:
            st = json.loads(r.read().decode("utf-8", "ignore"))
            return {
                "http": r.status,
                "qwen_state": st.get("qwen_state"),
                "voice": st.get("qwen_custom_voice") or st.get("qwen_voice"),
                "wifi_ssid": st.get("wifi_ssid"),
            }
    except Exception as e:
        return {"error": str(e)}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM4")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--watch", type=int, default=15)
    ap.add_argument("--app", default=str(DEFAULT_APP))
    args = ap.parse_args()

    app = Path(args.app)
    if not app.is_file():
        sys.exit(f"APP not found: {app}")

    flash_app(args.port, args.baud, app)
    boot = watch_boot(args.port, args.watch)
    print(
        f"BOOT watch={boot['watch_s']}s boots={boot['boots']} crashes={len(boot['crashes'])} "
        f"wakenet={boot['wakenet']} {boot['prefetch'] or 'boot_prefetch=unseen'} ip={boot['ip'] or '-'}"
    )
    if boot["crashes"]:
        for c in boot["crashes"][:3]:
            print("CRASH:", c)
        return 2
    if boot["ip"]:
        st = check_status(boot["ip"])
        print("HTTPS:", json.dumps(st, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
