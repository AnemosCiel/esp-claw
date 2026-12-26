--[[@skill
{
  "desc": "本机倒计时提醒，最多3个。set 传秒数和可选标签（最多48字节），list 查询，cancel 传编号，0 全部取消。",
  "params": {
    "action": {
      "type": "string",
      "enum": [
        "set",
        "list",
        "cancel"
      ]
    },
    "seconds": {
      "type": "integer",
      "min": 5,
      "max": 10800
    },
    "label": {
      "type": "string"
    },
    "id": {
      "type": "integer",
      "min": 0,
      "max": 3
    }
  },
  "required": [
    "action"
  ],
  "caps": [
    "timer"
  ]
}
]]
if args.action == "set" then
    if not args.seconds then return "请提供5秒到3小时的倒计时时长。" end
    local id = timer.set(args.seconds, args.label or "")
    if not id then return "已有3个倒计时，请先取消一个。" end
    return "已设倒计时" .. id .. "，" .. args.seconds .. "秒后提醒。" .. (args.label or "")
elseif args.action == "cancel" then
    if not args.id then return "请指定倒计时编号，0表示全部。" end
    local n = timer.cancel(args.id)
    if n == 0 then return "没有匹配的倒计时。" end
    return "已取消" .. n .. "个倒计时。"
end
local timers = timer.list()
if #timers == 0 then return "当前没有倒计时。" end
local text = ""
for i = 1, #timers do
    local t = timers[i]
    text = text .. t.id .. "号 " .. t.label .. " 剩余" .. t.seconds .. "秒。"
end
return text
