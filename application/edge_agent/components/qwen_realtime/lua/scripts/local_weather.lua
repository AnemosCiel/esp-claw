--[[@skill
{
  "desc": "查询当地或指定城市天气。city 省略或空为当地，指定时最多48字节。day 默认 today，明天用 tomorrow，两天用 both。只转述结果，失败说明原因，不编造。",
  "params": {
    "city": {
      "type": "string"
    },
    "day": {
      "type": "string",
      "enum": [
        "today",
        "tomorrow",
        "both"
      ]
    }
  },
  "caps": [
    "net"
  ]
}
]]
local w, err = net.weather(args.city or "")
if not w then
    if err == "missing_key" then
        return "请先在网页语音台配置高德 Web 服务 Key，再查询天气。"
    elseif err == "amap_error" then
        return "高德天气服务未能完成查询，请检查高德 Key 和服务额度。"
    elseif err == "location_failed" then
        return "未能自动定位，请告诉我城市名，或在网页里设置默认天气城市。"
    elseif err == "city_not_found" or err == "invalid_city" then
        return "没找到这个城市，请再说一遍完整的城市名。"
    elseif err == "timeout" then
        return "这次查询超时了，暂时没有天气数据，请稍后再试。"
    elseif err == "busy" then
        return "上一次查询还在结束中，请稍后再试。"
    end
    return "暂时没能获取可靠的天气数据，请稍后再试。"
end

local function forecast(label, d)
    return label .. "白天" .. d.dayweather .. "，" .. d.daytemp ..
        "度，夜间" .. d.nightweather .. "，" .. d.nighttemp .. "度。"
end

local text = (w.source == "ip" and "按网络定位，" or "") .. w.city
if args.day ~= "tomorrow" then
    text = text .. "现在" .. w.weather .. "，" .. w.temperature .. "度，湿度" ..
        w.humidity .. "%，" .. w.winddirection .. "风" .. w.windpower .. "级。" ..
        forecast("今天", w.today)
end
if args.day == "tomorrow" or args.day == "both" then text = text .. forecast("明天", w.tomorrow) end
return text
