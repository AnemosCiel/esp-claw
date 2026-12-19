local duration = require("lib.espclaw_duration")
local options = args or {}
local result = duration.format(options.seconds == nil and 3661 or options.seconds)
if print then print(result) end
return result
