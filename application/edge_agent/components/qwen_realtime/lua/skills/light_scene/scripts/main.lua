local scenes = {
    reading = {64, 48, 30, "阅读"},
    focus = {48, 56, 64, "专注"},
    relax = {36, 12, 5, "放松"},
    night = {8, 2, 0, "夜灯"}
}
local scene = scenes[args.scene]
local brightness = args.brightness or 100
local function scale(channel)
    return (channel * brightness + 99) // 100
end
device.light(scale(scene[1]), scale(scene[2]), scale(scene[3]))
return scene[4] .. "模式，亮度 " .. tostring(brightness) .. "%"
