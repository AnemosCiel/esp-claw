---
{
  "name": "local_weather",
  "description": "查询当地或指定城市天气。city 省略或空为当地，指定时最多48字节。day 默认 today，明天用 tomorrow，两天用 both。只转述结果，失败说明原因，不编造。",
  "realtime": {
    "parameters": {
      "type": "object",
      "properties": {
        "city": {"type": "string", "maxLength": 48},
        "day": {"type": "string", "enum": ["today", "tomorrow", "both"]}
      },
      "required": [],
      "additionalProperties": false
    }
  }
}
---

# 当地天气

运行 `{CUR_SKILL_DIR}/scripts/main.lua`。城市优先采用用户指定值，其次为默认设置，最后才用出口 IP 估算。天气数据来自高德 Web 服务，需在语音台配置高德 Key。
