# 项目状态

- 更新：2026-12-15；分支 `feat/s31-qwen-realtime`；一页配置和自动重启已实现，实板对话待验收，未发布。
- 一阶段：只配置 Wi-Fi 和有效的北京百炼 Key，保存启用后自动重启；对实板说一句，听见对应且可辨认的语音回答。速度、音质后续优化。
- 默认 `qwen3.5-omni-flash-realtime`、北京通用地址、Tina、`server_vad`；Qwen 3.8 专属地址保留高级配置，既有配置不静默覆盖。
- 已核准烧录的固件提交 `9d187e4a58`：干净 full 28 步 PASS，Host 1432、UI 112，见 `.ci/last-report.json`；报告对应烧录时固件提交，后续纯文档提交不改变固件。
- 交付 zip SHA-256：`d88c5840039a6dda6c4b7269030b205637ce6c8cc079310494517c47eadce596`。
- 2026-12-15 经用户授权，COM3 的 S31 16 MiB 已完整备份并 ROM 校验；按 `@flash_args` 全包写入 6/6，独立校验 6/6 匹配，未整片擦除。
- COM3 115200 启动 `ota_0`、`edge_agent v0.1.0-277-g9d187e4a`，观察 25.1 秒无异常重启，已打印配网、HTTPS 指纹及 `Returned from app_main`；浏览器核验、配置和真实对话待验。
- 现场使用 HTTPS 配置并核对浏览器与串口证书指纹；首次全包烧录须获授权并完整备份。实板端到端对话待验证。
- AEC、延迟、抖动、插话、故障恢复与掉电保持列后续专项；不含 Function Calling。
- 未合入主干、未推送；详见 [现场指南](../02_specs/S31_Qwen_guide.md)、[现场验收清单](../03_qa/S31_field_checklist.md)。
