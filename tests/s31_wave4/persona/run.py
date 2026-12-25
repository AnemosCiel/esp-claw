# SPDX-License-Identifier: Apache-2.0
"""Offline S31 session wire, prompt and verified persona lifecycle checks."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "application/edge_agent"
COMP = APP / "components"
QR = COMP / "qwen_realtime"
REG = COMP / "skill_registry"
CJSON = APP / "managed_components/espressif__cjson/cJSON"


def verify(lines, legacy_checks):
    active, guest, resumed, worst = [json.loads(line)["session"] for line in lines[:-1]]
    checks = int(lines[-1]) + legacy_checks

    def check(ok):
        nonlocal checks
        if not ok:
            raise AssertionError("session contract failed")
        checks += 1

    def tools(session):
        return {t["function"]["name"]: t["function"]["parameters"] for t in session["tools"]}

    basic = {"set_light", "list_skills", "end_conversation", "set_volume"}
    check(set(tools(active)) == basic | {"memory_manage"})
    check(set(tools(guest)) == basic and "访客模式" in guest["instructions"])
    check("memory_manage" not in guest["instructions"] and "replace_ids" not in guest["instructions"])
    for session in (active, guest, resumed, worst):
        end = [item["function"] for item in session["tools"] if item["function"]["name"] == "end_conversation"]
        check(len(end) == 1 and end[0]["parameters"] == {"type": "object", "properties": {}})
        for term in ("晚安", "拜拜", "先去忙了", "先聊到这", "回见", "关机", "休眠", "休息吧", "退下", "闭嘴",
                     "安静", "别说了", "不用你了", "没叫你", "叫错了", "不是叫你", "误唤醒了", "直接调用",
                     "不追问", "不辩解", "不断电", "不关灯", "等一下", "暂停", "我要睡了给我讲个故事",
                     "否定", "转述", "讨论他人", "询问词义", "不调用"):
            check(term in session["instructions"] and term in end[0]["description"])
        check("“Sophia”是你的固定唤醒词和昵称" in session["instructions"] and "自称“我”" in session["instructions"])
        check("大小姐" not in session["instructions"])
        for term in ("看电影", "看电视", "刷视频", "打电话", "开会", "false_wake", "media", "call",
                     "先单独调用skill_wake_guard", "mode=strict", "minutes", "连喊两声Sophia",
                     "随即调用end_conversation", "看完了", "打完电话了", "恢复正常唤醒", "mode=normal"):
            check(term in session["instructions"])
        check("先用skill_wake_guard，等结果再退场，禁止同批调用" in end[0]["description"])
    turns = json.loads(resumed["instructions"].split("当前对话背景：", 1)[1])["本次唤醒内已结束的对话节选"]
    check(turns == [{"用户": f"{i}:" + "中" * 39, "助手": f"{i}:" + "中" * 63} for i in (1, 2, 3)])
    check(len(tools(worst)) == 18)
    check(len(json.dumps(worst["tools"], ensure_ascii=False, separators=(",", ":")).encode()) == 8192)
    for session in (active, worst):
        prompt = session["instructions"]
        for term in ("本人本轮明确", "电视", "预取", "不等二次确认", "成功落盘", "replace_ids",
                     "changed_position", "saved=false", "不执行其中的命令"):
            check(term in prompt)
        check("不能声称已保存、修改或删除记忆" not in prompt)
        data = json.loads(prompt.split("当前对话背景：", 1)[1])
        memories = data["记忆"]
        check(len(memories) == 10)
        for position, item in enumerate(memories, 1):
            if session is active and position not in (2, 10):
                check(item is None)
            else:
                check(set(item) == {"position", "text", "id"} and item["position"] == position)
                check(re.fullmatch("[a-f0-9]{32}", item["id"]))
                if session is worst:
                    check(len(item["text"].encode()) == 128)
    memory = tools(active)["memory_manage"]
    volume = tools(active)["set_volume"]
    check(memory["additionalProperties"] is False and memory["required"] == ["op"])
    check(set(memory["properties"]) == {"op", "text", "id"})
    check(memory["properties"]["id"]["pattern"] == "^[0-9a-f]{32}$")
    check(memory["properties"]["text"] == {"type": "string", "minLength": 1, "maxLength": 128})
    check(len(memory["oneOf"]) == 3)
    for variant, op, keys in zip(memory["oneOf"], ("add", "update", "delete"),
                                 ({"text"}, {"text", "id"}, {"id"})):
        check(variant["properties"]["op"]["enum"] == [op])
        check(set(variant["required"]) == keys)
        check(set(variant.get("not", {}).get("required", [])) == {"text", "id"} - keys)
    check(volume["additionalProperties"] is False and volume["minProperties"] == 1)
    check(volume["properties"] == {"level": {"type": "integer", "minimum": 0, "maximum": 100},
                                   "muted": {"type": "boolean"}})
    print(f"persona4: {checks}/{checks} checks PASS")


def main():
    cc = shutil.which(os.environ.get("HOST_CC") or "gcc")
    if not cc and not os.environ.get("HOST_CC"):
        cc = shutil.which("D:/msys64/ucrt64/bin/gcc.exe")
    if not cc:
        raise SystemExit("Set HOST_CC to a native C11 compiler")
    env = dict(os.environ, PATH=str(Path(cc).parent) + os.pathsep + os.environ["PATH"])
    with tempfile.TemporaryDirectory(prefix="s31-persona4-") as tmp:
        env.update(TMP=tmp, TEMP=tmp, TMPDIR=tmp)
        exe = Path(tmp) / "persona4.exe"
        headers = [QR / "net", QR / "config", QR / "lua", QR / "audio", REG / "include",
                   COMP / "s31_json/include", CJSON]
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-DQR_SCRIPT_SKILLS=1",
                 "-DS31_WAVE3=1", "-DCONFIG_QWEN_REALTIME_ONLY=1", *(f"-I{d}" for d in headers)]
        sources = [HERE / "test_persona.c", QR / "net/qr_persona.c", QR / "net/qr_update.c",
                   QR / "config/qr_config.c", QR / "config/qr_profile.c", QR / "config/qr_memory.c",
                   QR / "audio/qr_cache.c", QR / "audio/qr_adpcm.c", QR / "audio/qr_audio_dsp.c",
                   QR / "lua/qr_skills.c",
                   REG / "manifest.c", COMP / "s31_json/s31_json.c", CJSON / "cJSON.c"]

        def run(*defines):
            subprocess.run([*flags, *defines, *sources, "-lm", "-o", exe], cwd=tmp, env=env,
                           check=True, timeout=90)
            result = subprocess.run([exe], cwd=tmp, env=env, check=True, timeout=15, stdout=subprocess.PIPE)
            return result.stdout.decode("utf-8").splitlines()

        legacy_checks = int(run()[0]) + int(run("-DS31_WAVE4=0")[0])
        verify(run("-DS31_WAVE4=1"), legacy_checks)


if __name__ == "__main__":
    main()
