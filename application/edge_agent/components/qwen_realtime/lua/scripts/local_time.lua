--[[@skill
{
  "desc": "查询今天日期或现在几点，使用设备的北京时间。时钟未同步时报告未同步。"
}
]]
local now = sys.time()
if not now then
    return "设备时钟尚未同步，无法提供北京时间"
end
return "北京时间 " .. now
