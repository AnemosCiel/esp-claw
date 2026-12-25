---
{
  "name": "wake_guard",
  "description": "防误唤。看电影、通话、误唤醒用 strict，等结果后简短确认再结束对话。恢复单声唤醒用 normal。",
  "realtime": {
    "allow_wake_guard": true,
    "parameters": {
      "type": "object",
      "properties": {
        "mode": {"type": "string", "enum": ["strict", "normal"]},
        "reason": {"type": "string", "enum": ["media", "call", "false_wake", "manual"]},
        "minutes": {"type": "integer", "minimum": 5, "maximum": 480}
      },
      "required": ["mode"],
      "additionalProperties": false
    }
  }
}
---

# 防误唤守护

运行 `{CUR_SKILL_DIR}/scripts/main.lua`。守护期间需在六秒内喊两声 Sophia。恢复单声唤醒、到期或设备重启后，守护结束。
