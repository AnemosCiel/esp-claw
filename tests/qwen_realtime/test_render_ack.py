# SPDX-License-Identifier: Apache-2.0
"""Offline protocol checks. No websockets dependency, environment key or external endpoint."""

import base64
from contextlib import redirect_stdout, redirect_stderr
import importlib.util
import io
import json
from pathlib import Path
import ssl
import sys
import tempfile
from types import SimpleNamespace
from unittest.mock import patch
import wave


SCRIPT = Path(__file__).resolve().parents[2] / "scripts/render_s31_ack.py"
SPEC = importlib.util.spec_from_file_location("render_s31_ack", SCRIPT)
client = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(client)
KEY = "dummy-for-offline-test"
WORKSPACE = "ws-offline-test"
PROMPT = b"\x20\x00\xde\xff" * 3000
REPLY = b"\x12\x00\xfc\xff" * 1600
checks = 0


def check(ok):
    global checks
    if not ok:
        raise AssertionError(f"offline render check {checks + 1}")
    checks += 1


def events(voice="Momo", line="在哦。", rate=24000):
    return [
        {"type": "session.created", "session": {"model": "qwen3.8-omni-flash-realtime"}},
        {"type": "session.updated", "session": {"audio": {"output": {
            "voice": voice, "format": {"type": "pcm", "sample_rate": rate}}}}},
        {"type": "input_audio_buffer.committed"},
        {"type": "response.created", "response": {"id": "private-id"}},
        {"type": "response.audio.delta", "response_id": "private-id",
         "delta": base64.b64encode(REPLY[:2000]).decode()},
        {"type": "response.audio.delta", "response_id": "private-id",
         "delta": base64.b64encode(REPLY[2000:]).decode()},
        {"type": "response.audio.done", "response_id": "private-id"},
        {"type": "response.audio_transcript.done", "response_id": "private-id", "transcript": line},
        {"type": "response.done", "response": {"id": "private-id", "status": "completed",
         "usage": {"total_tokens": 18, "input_tokens_details": {"audio_tokens": 7, "id": "private-id"},
                   "request_id": "private-id", "unknown": 42}}},
    ]


class FakeSocket:
    def __init__(self, incoming):
        self.sent = []
        self.incoming = iter(incoming)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def send(self, data):
        self.sent.append(json.loads(data))

    def recv(self, timeout):
        if not 0 < timeout <= 15:
            raise AssertionError("unbounded read")
        return json.dumps(next(self.incoming))


def check_protocol():
    for index, container in ((0, "session"), (1, "session"), (3, "response"), (-1, "response")):
        incoming = events()
        incoming[index][container]["model"] = "another-model"
        try:
            client.exchange(FakeSocket(incoming), "Momo", "wake", PROMPT)
        except client.Refused as exc:
            check(str(exc) == "model_mismatch")
        else:
            raise AssertionError("unexpected model accepted")

    for code, expected in (("InvalidApiKey", "service_auth"), ("AllocationQuota.FreeTierOnly", "service_quota"),
                           ("UnsupportedModel", "service_unsupported"), ("invalid_request_error", "service_parameters"),
                           ("Throttling.RateQuota", "service_rate_limit"), (KEY, "service_error")):
        error = {"message": KEY, "code": code}
        incoming = events()
        incoming[-1]["response"].update(status="failed", status_details={"error": error})
        for stream in ([{"type": "error", "error": error}], incoming):
            try:
                client.exchange(FakeSocket(stream), "Momo", "wake", PROMPT)
            except client.Refused as exc:
                check(str(exc) == expected)
            else:
                raise AssertionError("service failure accepted")

    for voice in ("Momo", "Cici", "Tina"):
        for event, phrase in (("wake", "在哦。"), ("interrupt", "你说。")):
            ws = FakeSocket(events(voice, phrase, 16000))
            audio, report = client.exchange(ws, voice, event, PROMPT)
            check(audio == REPLY and report["transcript"] == phrase and report["sample_rate"] == 16000)
            check(report["duration_ms"] == 200 and report["usage"] ==
                  {"total_tokens": 18, "input_tokens_details": {"audio_tokens": 7}})
            check([msg["type"] for msg in ws.sent] == ["session.update"] + ["input_audio_buffer.append"] * 4 +
                  ["input_audio_buffer.commit", "response.create"])
            check(b"".join(base64.b64decode(x["audio"]) for x in ws.sent[1:-2]) == PROMPT)
            session = ws.sent[0]["session"]
            check(phrase in session["instructions"] and session["turn_detection"] is None)
            check(session["voice"] == voice and session["modalities"] == ["text", "audio"])
            check(session["audio"]["input"]["format"] == {
                "type": "pcm", "sample_rate": 16000, "sample_format": "s16le", "channels": 1,
                "packing": "interleaved", "channel_layout": "mono"})
            check(session["audio"]["output"] == {"voice": voice, "format": {"type": "pcm", "sample_rate": 24000}})

    for incoming in (events("Cici"), events(line="在哦，你好！"), events(rate=8000), events()[:4] + events()[6:],
                     events()[:7] + events()[8:], [{"type": "error", "message": KEY}],
                     events()[:5] + [dict(events()[5], response_id="other")],
                     events()[:5] + [dict(events()[5], delta="!!!")],
                     events()[:7] + [events()[5]],
                     events()[:-1] + [{"type": "response.done", "response": {"id": "private-id", "status": "failed"}}],
                     events()[:-1] + [{"type": "response.done", "response": {"id": "other", "status": "completed"}}],
                     events()[:4] + [dict(events()[4], delta=base64.b64encode(bytes(288001)).decode())],
                     [{"type": "unknown"}] * 512):
        try:
            client.exchange(FakeSocket(incoming), "Momo", "wake", PROMPT)
        except (client.Refused, ValueError):
            check(True)
        else:
            raise AssertionError("invalid response accepted")


def check_cli(root):
    client.CI = root / ".ci"
    client.os = SimpleNamespace(environ={"DASHSCOPE_API_KEY": KEY})
    output = client.CI / "raw"
    args = ["--workspace", WORKSPACE, "--input-dir", str(root), "--output-dir", str(output),
            "--voice", "Momo", "--event", "wake"]
    calls = []

    def connect(url, **opts):
        calls.append((url, opts))
        if len(calls) > 1:
            raise RuntimeError(KEY + url + "private-id")
        return FakeSocket(events())

    def invoke(extra, expected, data=""):
        logs = io.StringIO()
        with patch.object(sys, "stdin", io.StringIO(data)), redirect_stdout(logs), redirect_stderr(logs):
            result = client.main(extra)
        check(result == expected)
        check(all(word not in logs.getvalue() for word in (WORKSPACE, KEY, "private-id", "wss://")))

    def write_prompt(rate):
        with wave.open(str(root / "wake.wav"), "wb") as wav:
            wav.setparams((1, 2, rate, 0, "NONE", ""))
            wav.writeframes(PROMPT)

    modules = {"websockets": SimpleNamespace(__version__="16.0"),
               "websockets.sync": SimpleNamespace(),
               "websockets.sync.client": SimpleNamespace(connect=connect)}
    with patch.dict(sys.modules, modules):
        invoke(args, 1)
        args.append("--allow-billing")
        for invalid in ("a.example.com", "-bad", "bad-", "x@other", "ws/a", "a" * 64, "ws\nx"):
            invoke([args[0], invalid, *args[2:]], 1)
        invoke(args + ["--output-dir", str(root)], 1)
        invoke(args + ["--voice", "unknown"], 1)
        invoke(args, 1)
        write_prompt(24000)
        invoke(args, 1)
        write_prompt(16000)
        invoke(args + ["--key-stdin"], 1, "bad key\n")
        check(not calls)
        invoke(args + ["--key-stdin"], 0, KEY + "\n")
        check(len(calls) == 1)
        url, opts = calls[0]
        check(url == "wss://ws-offline-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?"
              "model=qwen3.8-omni-flash-realtime")
        check(opts["proxy"] is None and opts["ssl"].check_hostname and opts["ssl"].verify_mode == ssl.CERT_REQUIRED)
        check(opts["additional_headers"] == {"Authorization": "Bearer " + KEY} and opts["logger"].disabled)
        with wave.open(str(output / "Momo-wake.wav"), "rb") as wav:
            check(wav.getframerate() == 24000 and wav.getnchannels() == 1 and wav.getsampwidth() == 2)
            check(wav.readframes(wav.getnframes()) == REPLY)
        meta = output / "Momo-wake.json"
        report = meta.read_text(encoding="utf-8")
        check(not any(x in report for x in (KEY, WORKSPACE, "private-id", "request_id", "wss://")))
        check(json.loads(report)["transcript"] == "在哦。")
        invoke(args, 0)
        check(len(calls) == 1 and meta.read_text(encoding="utf-8") == report)
        invoke(args + ["--voice", "Tina"], 1)
        check(len(calls) == 2 and not (output / "Tina-wake.wav").exists())
        meta.unlink()
        invoke(args, 1)
        check(len(calls) == 2)


if __name__ == "__main__":
    check_protocol()
    with tempfile.TemporaryDirectory() as tmp:
        check_cli(Path(tmp))
    print(f"render_ack: {checks}/{checks} checks PASS")
