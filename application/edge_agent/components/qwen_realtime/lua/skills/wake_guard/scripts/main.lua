local defaults = {media = 120, call = 30, false_wake = 45, manual = 60}
local state = device.wake_guard(args.mode, args.minutes or defaults[args.reason or "manual"])
if state.active and state.requires_double_wake then
    return "已开启防误唤模式" .. state.minutes_remaining .. "分钟，期间提高唤醒门槛，需在六秒内连喊两声 Sophia。"
end
return "已恢复正常单次唤醒。"
