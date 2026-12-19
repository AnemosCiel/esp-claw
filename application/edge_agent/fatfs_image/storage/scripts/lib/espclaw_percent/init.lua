-- SPDX-License-Identifier: Apache-2.0
local percent = {}

-- Return integer hundredths. Discount rates are deducted from the original.
function percent.calculate(amount, rate, mode)
    if (type and (type(amount) ~= "number" or type(rate) ~= "number"))
        or amount < 0 or amount > 10000000 or amount % 1 ~= 0
        or rate < 0 or rate > 100 or rate % 1 ~= 0 then return nil end
    amount, rate = amount | 0, rate | 0  -- normalize integral JSON floats
    if mode == "portion" then return amount * rate end
    if mode == "discount" then return amount * (100 - rate) end
    return nil
end

function percent.format(amount, rate, mode)
    local n = percent.calculate(amount, rate, mode)
    if not n then return "请检查金额、百分比和计算方式" end
    local label = mode == "discount" and "折后金额" or "所占数值"
    return label .. (n // 100) .. "." .. (n // 10 % 10) .. (n % 10)
end

return percent
