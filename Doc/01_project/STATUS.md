# 项目状态

2026-12-15 上一次资源重整已完成双模式预验收与复审，相关版本尚未烧录及实板验收。S31 默认实时语音专用构建，保留原双 OTA 分区和旧数据。启动路径为 `realtime_main` → Wi-Fi 与授时 → HTTP 只读状态和 HTTPS 配置 → Qwen 离线唤醒与会话。通用 Agent、Lua、WebIM 不进入专用镜像，关闭专用开关可恢复完整架构。资源重整代码提交 `4dbde295`，提交前 fast `.ci/qa-rt-9-fast.json` 30/30 PASS、Host 127761，`a5329720` 干净兼容构建 `.ci/qa-a5329720-compat.json` 18/18 PASS，耗时 284.078 秒；当前模型候选验收见下文。资源方案见[资源记录](../02_specs/S31_resource_budget.md)。

2026-12-16 · `feat/s31-qwen-realtime` · 当前候选未烧录、未发布，未合入主干或推送。

- 一阶段目标为配置 Wi-Fi、有效北京百炼 Key 和匹配的业务空间 ID，保存启用并自动重启；说“达妮娅”，听到提示音后提问，须听到对应且可辨认的回答。当前候选待实板验收。
- 下一步获授权后，复验最终包与活动槽、完整备份校验，再验证升级、唤醒、对话、灯控和声纹，记录音频及内存水位。
- 2026-12-16 候选新出厂或空配置默认 `qwen3.8-omni-flash-realtime`，须填写与 Key 匹配的业务空间 ID 生成北京专属地址；V1/V2 既有配置不自动改模型或地址，切换主机不携带旧密钥。旧 3.5 可一键选择 3.8 草稿，不自动迁移。Serena、`server_vad` 保持默认。
- 网页显示 HTTPS 状态报告的本次启动服务模型，区分未启用、旧版未报告及保存后未重启；草稿和已保存值不代表当前运行值，云端用量以百炼记录为准。实板验收仍待完成。
- 代码 `41e80c90` 干净 full 39/39、Host 127794、UI 438+484，见 `.ci/qa-41e80c90-full.json`；干净 compat 18/18，见 `.ci/qa-41e80c90-compat.json`。专用版 OTA 占比 70.42%、静态 DIRAM 22.04%。仅完成离线验证，实板与账单待核对；后续文档提交 HEAD 的验证以匹配提交的 `.ci/last-report.json` 为准。
- 本次 reviewer 未发现阻断问题；ego-browser 离线模拟已核对桌面及移动设备显示，375px 模拟重启后模型值刷新、待生效提示消失，零写入且未向真实模型发起请求。
- 仅 V1 原出厂组合在 RAM 中转换为 Serena，不回写；保存为 V2 后旧固件不能读取该记录。升级与回退须备份并核验。
- `26e73c74` 干净 full 32/32 PASS、Host 101311、UI 280，见 `.ci/qa-26e73c74-full.json`。后续交付以对应固件 HEAD 的 `.ci/last-report.json` 中 `git_dirty=false`、PASS full 为准。
- 慢网首播候选 dirty fast 24/24 PASS、Host 127241（audio 125565），前端仅包 verify，见 `.ci/qa-slowstart-fast.json`；候选尚未上板，C 回放的收益和等待代价见[资源记录](../02_specs/S31_resource_budget.md)。
- 现场 `9d187e4a58` 经授权烧录及校验，用户配置后听到间歇断音；复用配置重新联网后收到下行，可辨对话待确认。包比对及历史证据见[现场记录](../03_qa/S31_field_checklist.md)。
- 本地 Edge 158 浏览器脱敏录音转换 3/3 通过、61 秒拒绝，零上传和零麦克风；手机实测待办。

- `82007d73` 干净 full 32/32 PASS，Host 127241、UI 280，372.953 秒，见 `.ci/qa-82007d73-full.json`。唤醒原因候选 dirty fast 24/24 PASS、Host 127335，见 `.ci/qa-wake-cause-fast.json`；候选未现场验证。
