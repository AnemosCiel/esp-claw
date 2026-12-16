# SPDX-License-Identifier: Apache-2.0
"""Manually render raw S31 cues. Never invoked by builds; each requested clip may incur a charge."""

import argparse
import base64
import json
import logging
import os
from pathlib import Path
import re
import ssl
import sys
import time
import wave


CI = Path(__file__).resolve().parents[1] / ".ci"
MODEL = "qwen3.8-omni-flash-realtime"
VOICES = ("Momo", "Cici", "Tina")
LINES = {"wake": "在哦。", "interrupt": "你说。"}
LABEL = re.compile(r"[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?")


class Refused(Exception):
    """Only fixed diagnostic labels may reach the console."""


def require(condition, label):
    if not condition:
        raise Refused(label)


def service_error(error):
    # Diagnostics are a closed set, even if a server sends a private value in "code".
    if isinstance(error, dict):
        for field in ("code", "type"):
            code = re.sub("[^a-z0-9]", "", str(error.get(field, ""))[:128].lower())
            if code.startswith(("invalidapikey", "authentication", "unauthorized", "accessdenied", "forbidden")):
                return "service_auth"
            if code.startswith(("quota", "insufficientquota", "allocationquota", "arrearage", "insufficientbalance")):
                return "service_quota"
            if code.startswith(("unsupported", "notsupported", "modelnotfound", "invalidmodel")):
                return "service_unsupported"
            if code.startswith(("invalidparameter", "invalidrequest", "invalidargument", "badrequest")):
                return "service_parameters"
            if code.startswith(("ratelimit", "throttling", "toomanyrequests")):
                return "service_rate_limit"
    return "service_error"


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise Refused("invalid_arguments")


def read_input(path):
    require(path.is_file() and path.stat().st_size <= 512 * 1024, "invalid_input")
    with wave.open(str(path), "rb") as wav:
        require((wav.getnchannels(), wav.getsampwidth(), wav.getframerate(), wav.getcomptype())
                == (1, 2, 16000, "NONE"), "expected_pcm16_mono_16000")
        n = wav.getnframes()
        require(1600 <= n <= 15 * 16000, "input_duration")
        pcm = wav.readframes(n + 1)
    require(len(pcm) == 2 * n and any(pcm), "truncated_or_silent_input")
    return pcm


def session_update(voice, line):
    return {"type": "session.update", "session": {
        "instructions": f"请用温柔自然的中文，只朗读引号里的两个字：“{line}” 不要解释、问候或增加任何字词。",
        "modalities": ["text", "audio"], "voice": voice, "turn_detection": None,
        "audio": {
            "input": {"format": {"type": "pcm", "sample_rate": 16000, "sample_format": "s16le",
                                 "channels": 1, "packing": "interleaved", "channel_layout": "mono"}},
            "output": {"voice": voice, "format": {"type": "pcm", "sample_rate": 24000}},
        },
    }}


def output_rate(session, voice):
    output = session.get("audio", {}).get("output", {})
    fmt = output.get("format", {})
    require(session.get("voice", voice) == voice and output.get("voice", voice) == voice,
            "voice_mismatch")
    require(session.get("turn_detection") is None, "automatic_turn_detection")
    rate = fmt.get("sample_rate", 24000)
    require(session.get("output_audio_format", "pcm") == "pcm" and
            fmt.get("type", "pcm") == "pcm" and fmt.get("sample_format", "s16le") == "s16le" and
            fmt.get("channels", 1) == 1 and fmt.get("channel_layout", "mono") == "mono" and
            type(rate) is int and rate in (16000, 24000), "unexpected_audio_format")
    return rate


def usage_counts(usage, depth=0):
    # Only known counters. Never persist arbitrary response keys, identifiers or strings.
    if not isinstance(usage, dict) or depth > 3:
        return {}
    counts = {}
    for key, value in usage.items():
        if key in ("input_token_details", "output_token_details", "cached_tokens_details",
                   "input_tokens_details", "output_tokens_details"):
            counts[key] = usage_counts(value, depth + 1)
        elif key in ("total_tokens", "input_tokens", "output_tokens", "cached_tokens",
                     "text_tokens", "audio_tokens", "image_tokens", "reasoning_tokens") and type(value) is int:
            counts[key] = value
    return counts


def exchange(ws, voice, event, pcm):
    line = LINES[event]
    deadline = time.monotonic() + 45
    phase = "created"
    audio = bytearray()
    texts = []
    pieces = []
    audio_done = False

    def send(obj):
        require(time.monotonic() < deadline, "timeout")
        ws.send(json.dumps(obj, ensure_ascii=False, separators=(",", ":")))

    for _ in range(512):
        left = deadline - time.monotonic()
        require(left > 0, "timeout")
        msg = json.loads(ws.recv(timeout=min(left, 15)))
        kind = msg["type"]
        if kind == "error":
            raise Refused(service_error(msg.get("error", msg)))
        require(msg.get("model", MODEL) == MODEL, "model_mismatch")
        if kind in ("session.created", "session.updated"):
            require(msg.get("session", {}).get("model", MODEL) == MODEL, "model_mismatch")
        elif kind in ("response.created", "response.done"):
            require(msg["response"].get("model", MODEL) == MODEL, "model_mismatch")
        if kind == "session.created":
            require(phase == "created", "unexpected_session")
            send(session_update(voice, line))
            phase = "updated"
        elif kind == "session.updated":
            require(phase == "updated", "unexpected_session")
            rate = output_rate(msg.get("session", {}), voice)
            for i in range(0, len(pcm), 3200):
                send({"type": "input_audio_buffer.append",
                      "audio": base64.b64encode(pcm[i:i + 3200]).decode("ascii")})
            send({"type": "input_audio_buffer.commit"})
            send({"type": "response.create"})
            phase = "response"
        elif kind == "response.created":
            require(phase == "response", "unexpected_response")
            rid = msg["response"]["id"]
            require(isinstance(rid, str) and 0 < len(rid) <= 256, "missing_response_id")
            phase = "stream"
        elif kind.startswith("response."):
            require(phase == "stream", "unexpected_response")
            if kind == "response.done":
                response = msg["response"]
                require(response.get("id") == rid, "response_mismatch")
                if response.get("status") != "completed":
                    details = response.get("status_details")
                    if isinstance(details, dict) and "error" in details:
                        raise Refused(service_error(details["error"]))
                    raise Refused("incomplete_response")
                for item in response.get("output", []):
                    for content in item.get("content", []):
                        text = content.get("transcript") or content.get("text")
                        if text:
                            texts.append(text)
                if not texts and pieces:
                    texts.append("".join(pieces))
                require(texts and all(isinstance(t, str) and
                        re.sub(r"[\s。！!~～，,.？?]", "", t) == line[:-1] for t in texts),
                        "transcript_mismatch")
                require(len(audio) >= rate * 2 * 0.08 and len(audio) % 2 == 0 and any(audio),
                        "missing_or_invalid_audio")
                return audio, dict(voice=voice, event=event, transcript=texts[0].strip(),
                                   sample_rate=rate, duration_ms=round(len(audio) * 500 / rate),
                                   usage=usage_counts(response.get("usage")))
            if kind not in ("response.audio.delta", "response.audio.done", "response.text.done",
                            "response.audio_transcript.done", "response.audio_transcript.delta"):
                continue
            require(msg.get("response_id") == rid, "response_mismatch")
            if kind == "response.audio.delta":
                require(not audio_done, "late_audio")
                chunk = base64.b64decode(msg["delta"], validate=True)
                require(chunk and len(audio) + len(chunk) <= 2 * rate * 6, "audio_limit")
                audio.extend(chunk)
            elif kind == "response.audio.done":
                audio_done = True
            elif kind == "response.audio_transcript.delta":
                require(len(msg["delta"]) <= 128, "transcript_limit")
                pieces.append(msg["delta"])
            else:
                texts.append(msg["text" if kind == "response.text.done" else "transcript"])
    raise Refused("event_limit")


def render(workspace, key, voice, event, pcm):
    # The synchronous websockets 16 handshake raises on redirects. Never
    # use automatic reconnect, a proxy, an arbitrary endpoint or debug logs.
    require(LABEL.fullmatch(workspace) and voice in VOICES and event in LINES, "invalid_target")
    import websockets
    from websockets.sync.client import connect
    require(websockets.__version__.split(".")[0] == "16", "requires_websockets_16")
    logger = logging.Logger("s31_ack")
    logger.disabled = True
    uri = f"wss://{workspace}.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model={MODEL}"
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.load_default_certs()
    with connect(uri, ssl=context, proxy=None, logger=logger,
                 additional_headers={"Authorization": f"Bearer {key}"}, compression=None,
                 open_timeout=10, close_timeout=3, max_size=512 * 1024, max_queue=8) as ws:
        return exchange(ws, voice, event, pcm)


def run(argv):
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--workspace", required=True)
    parser.add_argument("--input-dir", type=Path, required=True)
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--voice", choices=VOICES)
    parser.add_argument("--event", choices=LINES)
    parser.add_argument("--allow-billing", action="store_true")
    parser.add_argument("--key-stdin", action="store_true")
    args = parser.parse_args(argv)
    require(args.allow_billing, "billing_not_authorized")
    require(LABEL.fullmatch(args.workspace), "invalid_workspace")
    dest = args.output_dir.resolve()
    require(CI.resolve() in dest.parents, "expected_output_under_ci")
    dest.mkdir(parents=True, exist_ok=True)
    jobs = []
    for voice in ([args.voice] if args.voice else VOICES):
        for event in ([args.event] if args.event else LINES):
            stem = f"{voice}-{event}"
            wav, meta = dest / (stem + ".wav"), dest / (stem + ".json")
            if wav.is_file() and meta.is_file():
                print(stem, "skipped_existing")
                continue
            require(not wav.exists() and not meta.exists(), "partial_output_exists")
            jobs.append((voice, event, wav, meta, read_input(args.input_dir / (event + ".wav"))))
    if not jobs:
        return
    key = (sys.stdin.readline(512).rstrip("\r\n") if args.key_stdin else os.environ.get("DASHSCOPE_API_KEY", ""))
    require(re.fullmatch(r"[A-Za-z0-9._-]{8,255}", key), "missing_or_invalid_key")
    for voice, event, wav, meta, pcm in jobs:
        print(voice, event, "requesting", flush=True)
        audio, report = render(args.workspace, key, voice, event, pcm)
        with wav.open("xb") as raw, wave.open(raw, "wb") as writer:
            writer.setparams((1, 2, report["sample_rate"], 0, "NONE", ""))
            writer.writeframes(audio)
        with meta.open("x", encoding="utf-8") as out:
            json.dump(report, out, ensure_ascii=False, indent=2)
        print(voice, event, report["duration_ms"], "ms", flush=True)


def main(argv=None):
    try:
        run(argv)
        return 0
    except Refused as exc:
        code = str(exc)
    except TimeoutError:
        code = "timeout"
    except Exception as exc:
        status = getattr(getattr(exc, "response", None), "status_code", None)
        code = f"http_{status}" if type(status) is int and 300 <= status <= 599 else "request_or_file_error"
    print("render stopped:", code, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
