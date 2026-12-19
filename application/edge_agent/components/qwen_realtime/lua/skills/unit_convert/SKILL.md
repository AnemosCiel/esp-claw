---
{
  "name": "unit_convert",
  "description": "整数单位换算，c_to_f 摄氏转华氏，f_to_c 反向，km_to_mi 公里转英里，mi_to_km 反向。保留两位小数。",
  "realtime": {
    "parameters": {
      "type": "object",
      "properties": {
        "value": {"type": "integer", "minimum": -100000, "maximum": 100000},
        "mode": {"type": "string", "enum": ["c_to_f", "f_to_c", "km_to_mi", "mi_to_km"]}
      },
      "required": ["value", "mode"],
      "additionalProperties": false
    }
  }
}
---

# 单位换算

运行 `{CUR_SKILL_DIR}/scripts/espclaw_units.lua`。例如 25 摄氏度对应 77 华氏度。
