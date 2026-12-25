---
{
  "name": "timer_alarm",
  "description": "本机倒计时提醒，最多3个。set 传秒数和可选标签（最多48字节），list 查询，cancel 传编号，0 全部取消。",
  "realtime": {
    "parameters": {
      "type": "object",
      "properties": {
        "action": {"type": "string", "enum": ["set", "list", "cancel"]},
        "seconds": {"type": "integer", "minimum": 5, "maximum": 10800},
        "label": {"type": "string", "maxLength": 48},
        "id": {"type": "integer", "minimum": 0, "maximum": 3}
      },
      "required": ["action"],
      "additionalProperties": false
    }
  }
}
---

# 本机倒计时

运行 `{CUR_SKILL_DIR}/scripts/main.lua`。倒计时在待机期间继续，重启后清空。
