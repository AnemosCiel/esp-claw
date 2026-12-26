--[[@skill
{
  "desc": "防误唤。看电影、通话、误唤醒用 strict，等结果后简短确认再结束对话。恢复单声唤醒用 normal。",
  "params": {
    "mode": {
      "type": "string",
      "enum": [
        "strict",
        "normal"
      ]
    },
    "reason": {
      "type": "string",
      "enum": [
        "media",
        "call",
        "false_wake",
        "manual"
      ]
    },
    "minutes": {
      "type": "integer",
      "min": 5,
      "max": 480
    }
  },
  "required": [
    "mode"
  ],
  "caps": [
    "audio"
  ]
}
]]
local defaults = {media = 120, call = 30, false_wake = 45, manual = 60}
local state = audio.wake_guard(args.mode, args.minutes or defaults[args.reason or "manual"])
if state.active and state.requires_double_wake then
    return "已开启防误唤模式" .. state.minutes_remaining .. "分钟，期间提高唤醒门槛，需在六秒内连喊两声 Sophia。"
end
return "已恢复正常单次唤醒。"
