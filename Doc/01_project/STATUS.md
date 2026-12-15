# 项目状态

- 更新：2026-12-15；分支 `feat/s31-qwen-realtime`；一页配置和自动重启已实现，实板对话待验收，未发布。
- 一阶段：只配置 Wi-Fi 和有效的北京百炼 Key，保存启用后自动重启；对实板说一句，听见对应且可辨认的语音回答。速度、音质后续优化。
- 默认 `qwen3.5-omni-flash-realtime`、北京通用地址、Tina、`server_vad`；Qwen 3.8 专属地址保留高级配置，既有配置不静默覆盖。
- 此前审查及 QA 为旧版本证据，不等同当前改动通过；最终以匹配 HEAD、`git_dirty=false` 的 `.ci/last-report.json` PASS full 报告为准。
- 现场使用 HTTPS 配置并核对浏览器与串口证书指纹；首次全包烧录须获授权并完整备份。实板端到端对话待验证。
- AEC、延迟、抖动、插话、故障恢复与掉电保持列后续专项；不含 Function Calling。
- 未合入主干、未推送；详见 [现场指南](../02_specs/S31_Qwen_guide.md)、[现场验收清单](../03_qa/S31_field_checklist.md)。
