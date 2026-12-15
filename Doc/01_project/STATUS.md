# 项目状态

2026-12-15 资源重整实现已完成，双模式预验收与复审通过，尚未烧录及实板验收。S31 默认实时语音专用构建，保留原双 OTA 分区和旧数据。启动路径为 `realtime_main` → Wi-Fi 与授时 → HTTP 只读状态和 HTTPS 配置 → Qwen 离线唤醒与会话。通用 Agent、Lua、WebIM 不进入专用镜像，关闭专用开关可恢复完整架构。代码提交 `4dbde295`，提交前 fast `.ci/qa-rt-9-fast.json` 30/30 PASS、Host 127761，`a5329720` 干净兼容构建 `.ci/qa-a5329720-compat.json` 18/18 PASS，耗时 284.078 秒；交付须核对 `.ci/last-report.json` 为匹配 HEAD 的干净 full PASS。资源方案见[资源记录](../02_specs/S31_resource_budget.md)。

2026-12-15 · `feat/s31-qwen-realtime` · 当前候选未烧录、未发布，未合入主干或推送。

- 一阶段目标为配置 Wi-Fi 和有效北京百炼 Key，保存启用并自动重启；说“达妮娅”，听到提示音后提问，须听到对应且可辨认的回答。当前候选待实板验收。
- 下一步获授权后，复验最终包与活动槽、完整备份校验，再验证升级、唤醒、对话、灯控和声纹，记录音频及内存水位。
- 默认北京通用地址、`qwen3.5-omni-flash-realtime`、Serena、`server_vad`；离线唤醒后可连续对话，30 秒空闲或口令退回待机，支持 D7 灯控、可选声纹筛选和数值诊断。3.8 使用业务空间地址。
- 仅 V1 原出厂组合在 RAM 中转换为 Serena，不回写；保存为 V2 后旧固件不能读取该记录。升级与回退须备份并核验。
- `26e73c74` 干净 full 32/32 PASS、Host 101311、UI 280，见 `.ci/qa-26e73c74-full.json`。后续交付以对应固件 HEAD 的 `.ci/last-report.json` 中 `git_dirty=false`、PASS full 为准。
- 慢网首播候选 dirty fast 24/24 PASS、Host 127241（audio 125565），前端仅包 verify，见 `.ci/qa-slowstart-fast.json`；候选尚未上板，C 回放的收益和等待代价见[资源记录](../02_specs/S31_resource_budget.md)。
- 现场 `9d187e4a58` 经授权烧录及校验，用户配置后听到间歇断音；复用配置重新联网后收到下行，可辨对话待确认。包比对及历史证据见[现场记录](../03_qa/S31_field_checklist.md)。
- 本地 Edge 158 浏览器脱敏录音转换 3/3 通过、61 秒拒绝，零上传和零麦克风；手机实测待办。

- `82007d73` 干净 full 32/32 PASS，Host 127241、UI 280，372.953 秒，见 `.ci/qa-82007d73-full.json`。唤醒原因候选 dirty fast 24/24 PASS、Host 127335，见 `.ci/qa-wake-cause-fast.json`；候选未现场验证。
