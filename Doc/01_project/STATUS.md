# 项目状态

2026-12-16 最新候选基于 `5874e3fc` 开发，独立审查无阻断；正式 QA 和实板验收待完成。唯一固定唤醒词为“千问大小姐”；三人手动选档，关系、情绪与陪伴及每人四条记忆本机保存，无单独称呼字段；音色仅改变表达。配网页保留 Wi-Fi、Key、模型、音色等配置，HTTPS 独立人设页为无图文字卡并按需加载档案。长会话去重可能保守跳过记忆写入，详见[现场指南](../02_specs/S31_Qwen_guide.md)及[验收清单](../03_qa/S31_field_checklist.md)。历史报告和以下旧唤醒词不代表本轮结果。

本轮 dirty 工作区预检 frontend 12/12 PASS、UI 697+757，见 `.ci/qa-soul-frontend-text.json`；fast 34/34 PASS、Host 129642、56.204 秒，见 `.ci/qa-soul-fast-text.json`。ego-browser 在 320–1280 七个宽度核对无图、无溢出及默认不读写档案；上述均非干净提交或实板验收。正式索引 `.ci/qa-<当前提交短哈希>-full.json` 和 `.ci/qa-<当前提交短哈希>-compat.json`，须核对 git_head 与 git_dirty，不预设通过。

以下为历史状态，版本和结果仅适用于各自记录。

2026-12-15 上一次资源重整已完成双模式预验收与复审，相关版本尚未烧录及实板验收。S31 默认实时语音专用构建，保留原双 OTA 分区和旧数据。启动路径为 `realtime_main` → Wi-Fi 与授时 → HTTP 只读状态和 HTTPS 配置 → Qwen 离线唤醒与会话。通用 Agent、Lua、WebIM 不进入专用镜像，关闭专用开关可恢复完整架构。资源重整代码提交 `4dbde295`，提交前 fast `.ci/qa-rt-9-fast.json` 30/30 PASS、Host 127761，`a5329720` 干净兼容构建 `.ci/qa-a5329720-compat.json` 18/18 PASS，耗时 284.078 秒；当前模型候选验收见下文。资源方案见[资源记录](../02_specs/S31_resource_budget.md)。

2026-12-16 · `feat/s31-qwen-realtime` · 当前候选未烧录、未发布，未合入主干或推送。

- 一阶段目标为配置 Wi-Fi、有效北京百炼 Key 和匹配的业务空间 ID，保存启用并重启；说“茉兔”（mo tu）或 Momo（mo mo），听到应答后提问，须听到对应且可辨认的回答。当前候选待实板验收。
- 下一步获授权后，复验最终包与活动槽、完整备份校验，再验证升级、唤醒、对话、灯控和声纹，记录音频及内存水位。
- 当前候选新配置默认 `qwen3.8-omni-flash-realtime`、Momo、`semantic_vad`，需与 Key 匹配的业务空间 ID；3.8 可选 Momo/Cici/Tina，3.5 可选 Momo/Tina。保留有效旧配置及 V1 Tina/Serena，不自动切换账号或模型，换主机不携带旧 Key。
- EdgeCraft 风格配网页提供模型、音色、Key、业务空间、运行模型及手动扫描；支持 STA、AP+STA、单独确认 AP，兼容旧网页，不移植监控。配置仅 HTTPS。待机本地 MN7 唤醒；播放中识别“等一下”“暂停”“停一下”，不启用单字“停”，其他声音不上行。
- 已用获授权的 3.8 生成并核听 Momo/Cici/Tina 各两句本地应答，QRA1 包 31696 字节；C 解码复听包的逐字节摘要与内嵌包一致、峰值未削波，信噪比 21.188–28.803 dB。现场仍须核对播放、打断、尾音、误触、儿童及视频声音、首字截断、内存与连续性。声纹可选，不建议用于消除背景音，不提供独占人或身份鉴权保证。
- 网页显示 HTTPS 状态报告的本次启动服务模型，区分未启用、旧版未报告及保存后未重启；草稿和已保存值不代表当前运行值，云端用量以百炼记录为准。实板验收仍待完成。
- 带素材 fast 预检 32/32、Host 128411，见 `.ci/qa-momo-fast-voices.json`。最终文案 frontend 12/12、UI 553+607，见 `.ci/qa-momo-frontend-voices.json`。两次预检均有未提交修改，最终验收以匹配提交的干净 full/compat 报告及 `.ci/last-report.json` 为准。当前未上板。
- 素材生成已获授权，临时开发 Key 已删除；不在项目文档或仓库保存凭据。
- 历史代码 `41e80c90` 干净 full 39/39、compat 18/18，见 `.ci/qa-41e80c90-full.json`、`.ci/qa-41e80c90-compat.json`，不代表当前候选通过；历史浏览器模拟亦不等于现场验证。最终验收以匹配 HEAD 的干净 `.ci/last-report.json` 为准。
- 保存为 V2 后旧固件不能读取该记录。升级与回退须备份并核验。
- `26e73c74` 干净 full 32/32 PASS、Host 101311、UI 280，见 `.ci/qa-26e73c74-full.json`。后续交付以对应固件 HEAD 的 `.ci/last-report.json` 中 `git_dirty=false`、PASS full 为准。
- 慢网首播候选 dirty fast 24/24 PASS、Host 127241（audio 125565），前端仅包 verify，见 `.ci/qa-slowstart-fast.json`；候选尚未上板，C 回放的收益和等待代价见[资源记录](../02_specs/S31_resource_budget.md)。
- 现场 `9d187e4a58` 经授权烧录及校验，用户配置后听到间歇断音；复用配置重新联网后收到下行，可辨对话待确认。包比对及历史证据见[现场记录](../03_qa/S31_field_checklist.md)。
- 本地 Edge 158 浏览器脱敏录音转换 3/3 通过、61 秒拒绝，零上传和零麦克风；手机实测待办。

- `82007d73` 干净 full 32/32 PASS，Host 127241、UI 280，372.953 秒，见 `.ci/qa-82007d73-full.json`。唤醒原因候选 dirty fast 24/24 PASS、Host 127335，见 `.ci/qa-wake-cause-fast.json`；候选未现场验证。
