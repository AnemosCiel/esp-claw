---
{
  "name": "percentage",
  "description": "整数金额与百分数。portion 计算指定比例，discount 减去该比例后求折后价，八折填 percent=20。",
  "realtime": {
    "parameters": {
      "type": "object",
      "properties": {
        "amount": {"type": "integer", "minimum": 0, "maximum": 10000000},
        "percent": {"type": "integer", "minimum": 0, "maximum": 100},
        "mode": {"type": "string", "enum": ["portion", "discount"]}
      },
      "required": ["amount", "percent", "mode"],
      "additionalProperties": false
    }
  }
}
---

# 百分比和折扣

运行 `{CUR_SKILL_DIR}/scripts/espclaw_percent.lua`。例如 199 元减去 20% 后为 159.20 元。
