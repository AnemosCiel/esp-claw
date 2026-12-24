-- WMO codes returned by Open-Meteo. Keep unrecognized conditions explicit.
local w, err = device.weather(args.city or "")
if not w then
    if err == "location_failed" then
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

local conditions = {
    [0]="晴", [1]="大致晴朗", [2]="多云", [3]="阴",
    [45]="有雾", [48]="雾凇",
    [51]="微量毛毛雨", [53]="毛毛雨", [55]="较强毛毛雨",
    [56]="冻毛毛雨", [57]="较强冻毛毛雨",
    [61]="小雨", [63]="中雨", [65]="大雨", [66]="冻雨", [67]="较强冻雨",
    [71]="小雪", [73]="中雪", [75]="大雪", [77]="雪粒",
    [80]="小阵雨", [81]="阵雨", [82]="强阵雨",
    [85]="阵雪", [86]="强阵雪",
    [95]="雷雨", [96]="雷雨伴冰雹", [99]="雷雨伴强冰雹"
}
local function sky(code)
    return conditions[code] or "天气状况未知"
end
local function forecast(label, d)
    return label .. sky(d.code) .. "，" .. d.low .. "到" .. d.high .. "度。"
end

local text = (w.source == "ip" and "按网络定位，" or "") .. w.city ..
    "现在" .. sky(w.code) .. "，气温" .. w.temperature .. "度，体感" .. w.apparent ..
    "度，湿度" .. w.humidity .. "%，风速每小时" .. w.wind .. "公里。"
if args.day ~= "tomorrow" then text = text .. forecast("今天", w.today) end
if args.day == "tomorrow" or args.day == "both" then text = text .. forecast("明天", w.tomorrow) end
return text
