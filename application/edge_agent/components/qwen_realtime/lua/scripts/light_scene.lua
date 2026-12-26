--[[@skill
{
  "desc": "把灯调成阅读 reading、专注 focus、放松 relax 或夜灯 night 模式。可指定亮度百分比，默认 100%。",
  "params": {
    "scene": {
      "type": "string",
      "enum": [
        "reading",
        "focus",
        "relax",
        "night"
      ]
    },
    "brightness": {
      "type": "integer",
      "min": 1,
      "max": 100
    }
  },
  "required": [
    "scene"
  ],
  "caps": [
    "led"
  ]
}
]]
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
led.set(scale(scene[1]), scale(scene[2]), scale(scene[3]))
return scene[4] .. "模式，亮度 " .. tostring(brightness) .. "%"
