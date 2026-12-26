--[[@skill
{
  "desc": "查询设备开机后运行了多少秒，以及内部内存和 PSRAM 各还剩多少 KiB。"
}
]]
local mem = sys.mem()
return "已运行 " .. tostring(sys.uptime_ms() // 1000) .. " 秒，内部可用内存 "
    .. tostring(mem.internal_free_kb) .. " KiB，PSRAM 可用 "
    .. tostring(mem.psram_free_kb) .. " KiB"
