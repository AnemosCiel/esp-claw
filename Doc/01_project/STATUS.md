# 项目状态

2026-12-19（UTC+8）｜分支 `feat/s31-qwen-realtime`｜现板功能基准 `94244d19`。

- 现板净树 fast 45/45、Host 133530，reviewer PASS；启动 QA 7/7，见 `.ci/qa-94244d19-fast.json` 及 `.ci/field-94244d19/` 摘要。
- 用户对现板主观听感反馈“可以了”；这不是客观声学延迟、误唤率或全面验收结论。
- 唤醒词“大小姐”；Qwen 3.8 单模型、三音色、本地档案与受限 Lua 技能，详见 [功能规格](../02_specs/S31_requirements.md)。
- 待办：核验 [架构说明](../02_specs/S31_architecture.md) 与最终代码；按 [现场验收](../03_qa/S31_field_checklist.md) 完成尚未覆盖的边界及声学测量；风险见 [已知问题](KNOWN_ISSUES.md)。
- 禁止未经授权烧录、擦除、合主干或推送；升级前确认活动槽并备份校验。不得记录凭据或敏感对话。
