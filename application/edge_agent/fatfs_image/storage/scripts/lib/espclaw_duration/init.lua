-- SPDX-License-Identifier: Apache-2.0
local duration = {}

function duration.split(seconds)
    if (type and type(seconds) ~= "number") or seconds < 0 or seconds > 2147483647 or seconds % 1 ~= 0 then
        return nil
    end
    -- The generic CLI passes JSON numbers as floats; normalize before formatting.
    seconds = seconds | 0
    return seconds // 3600, seconds // 60 % 60, seconds % 60
end

function duration.format(seconds)
    local h, m, s = duration.split(seconds)
    if not h then return "请输入 0 到 2147483647 之间的整数秒数" end
    return h .. "小时" .. m .. "分钟" .. s .. "秒"
end

return duration
