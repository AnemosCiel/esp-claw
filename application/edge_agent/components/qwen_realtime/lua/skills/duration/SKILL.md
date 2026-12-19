---
{
  "name": "duration",
  "description": "把总秒数分解成小时、分钟和秒，小时可超过 24。",
  "realtime": {
    "parameters": {
      "type": "object",
      "properties": {
        "seconds": {"type": "integer", "minimum": 0, "maximum": 2147483647}
      },
      "required": ["seconds"],
      "additionalProperties": false
    }
  }
}
---

# 时长换算

运行 `{CUR_SKILL_DIR}/scripts/espclaw_duration.lua`。例如 3661 秒对应 1 小时 1 分钟 1 秒。
