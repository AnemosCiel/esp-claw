---
{
  "name": "light_scene",
  "description": "把灯调成阅读 reading、专注 focus、放松 relax 或夜灯 night 模式。可指定亮度百分比，默认 100%。",
  "realtime": {
    "allow_light": true,
    "parameters": {
      "type": "object",
      "properties": {
        "scene": {"type": "string", "enum": ["reading", "focus", "relax", "night"]},
        "brightness": {"type": "integer", "minimum": 1, "maximum": 100}
      },
      "required": ["scene"],
      "additionalProperties": false
    }
  }
}
---

# 灯光场景

运行 `{CUR_SKILL_DIR}/scripts/main.lua`，按所选场景的最高亮度等比例调光。
