# 项目状态

2026-12-19（UTC+8）｜分支 `feat/s31-qwen-realtime`｜实板 `94244d19`｜候选 `a28d53ab`。

- 候选净树 fast 47/47 PASS，16 组 Host 共 119099 项检查。EdgeCraft 真客户端 1025 B 经主机桥互通，独立 reviewer 复核 PASS。报告 `.ci/last-report.json`。候选尚未烧录。
- 实板版本 `94244d19` 启动 QA 7/7。用户反馈听感“可以了”，仅代表现板主观体验，不代表客观声学指标或全面验收。证据 `.ci/qa-94244d19-fast.json` 与 `.ci/field-94244d19/`。
- 固定唤醒词“大小姐”，Qwen 3.8 单模型、三音色、本地档案和受限 Lua 技能。详见 [功能规格](../02_specs/S31_requirements.md) 与 [架构说明](../02_specs/S31_architecture.md)。
- [脚本目录与 CLI](../02_specs/S31_Lua_skills.md) 和 [控制协议](../02_specs/S31_control_protocol.md) 已整理。各通道验证均为主机模拟，只有 USB 物理适配待上板，其余通道未开放。文件保存依赖已初始化且可挂载的 storage FAT，内置技能独立可用。本轮未烧录、重置或格式化 DATA。
- 待办按 [现场验收](../03_qa/S31_field_checklist.md) 完成未覆盖的边界与声学测量，风险见 [已知问题](KNOWN_ISSUES.md)。
- 禁止未经授权烧录、擦除、合主干或推送。升级前确认活动槽并备份校验，不记录凭据或敏感对话。
