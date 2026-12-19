local units = require("lib.espclaw_units")
local options = args or {}
if options.value == nil and options.mode == nil then options = {value = 25, mode = "c_to_f"} end
local result = units.format(options.value, options.mode)
if print then print(result) end
return result
