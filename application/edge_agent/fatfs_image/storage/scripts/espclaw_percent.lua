local percent = require("lib.espclaw_percent")
local options = args or {}
if options.amount == nil and options.percent == nil and options.mode == nil then
    options = {amount = 199, percent = 20, mode = "discount"}
end
local result = percent.format(options.amount, options.percent, options.mode)
if print then print(result) end
return result
