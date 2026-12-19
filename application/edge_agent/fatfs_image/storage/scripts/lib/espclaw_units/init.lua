-- SPDX-License-Identifier: Apache-2.0
local units = {}

-- Round a rational value to hundredths, with ties away from zero.
local function rounded(n, divisor)
    local magnitude = n < 0 and -n or n
    local value = (magnitude * 100 + divisor // 2) // divisor
    return n < 0 and -value or value
end

-- Return integer hundredths and unit. One mile is exactly 25146/15625 km.
function units.convert(value, mode)
    if (type and type(value) ~= "number") or value < -100000 or value > 100000 or value % 1 ~= 0 then
        return nil
    end
    value = value | 0  -- normalize integral JSON floats before fixed-point math
    if mode == "c_to_f" then return value * 180 + 3200, "华氏度" end
    if mode == "f_to_c" then return rounded((value - 32) * 5, 9), "摄氏度" end
    local mul, div, label
    if mode == "km_to_mi" then mul, div, label = 15625, 25146, "英里"
    elseif mode == "mi_to_km" then mul, div, label = 25146, 15625, "公里"
    else return nil end
    -- Split before multiplication to stay within signed 32-bit Lua integers.
    local magnitude = value < 0 and -value or value
    local whole = magnitude // div * mul
    local remainder = magnitude % div * mul
    local total = (whole + remainder // div) * 100 + rounded(remainder % div, div)
    return value < 0 and -total or total, label
end

function units.format(value, mode)
    local v, label = units.convert(value, mode)
    if not v then return "请选择有效的换算方向并输入正负十万以内的整数" end
    local n = v < 0 and -v or v
    return (v < 0 and "-" or "") .. (n // 100) .. "." .. (n // 10 % 10) .. (n % 10) .. label
end

return units
