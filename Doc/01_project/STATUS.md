# 项目状态

## 方案 C 离线候选

2026-12-25（UTC+8）｜`feat/s31-voice-ux-sprint-a`｜受测提交 `95f86d702f56aeff2b6bb00b11bf2683b4edd27b`，基线 `b9740585cb2104effad004ae5cd230bfd28fa884`。WakeNet 10 Sophia、Lua 语义守护与会话期 Wi-Fi 省电策略已完成离线独立复核及净树三联 QA。专用版 OTA 94.061%，兼容版剩余 4,400 B。具体资源、哈希、风险和试烧前核验见[方案 C 离线验收](../03_qa/bench/S31_wakenet_sophia_lua_guard.md)及[任务记录](../../openspec/changes/20261225-s31-wakenet-sophia-lua-guard/tasks.md)。本候选尚未经授权试烧或实板验证。

## 三控制台 Web 历史离线验收

2026-12-25（UTC+8）｜`feat/s31-voice-ux-sprint-a`｜三控制台 Web 离线候选 `f21fdd051583a65eb0ebb88fab9cd77f256487d8` 已通过独立审查与净树三联 QA。full 126/126、compat 19/19、frontend 12/12，均零失败和零跳过。专用版 OTA 77.0837%，兼容版余量 4,400 B，高于红线 48 B。详细证据和交付清单见 [三控制台离线验收](../03_qa/bench/S31_web_console_f21fdd05.md)。本轮未操作实板，试烧等待老板另行授权。

## Sprint A2 现场状态

2026-12-24（UTC+8）｜`feat/s31-voice-ux-sprint-a`｜Sprint A2 专用版 `c90f9273` 已按老板与 PM 授权从 `ota_1` 启动。COM4 已释放。APP 与末扇区保留的 3,968 B、8 KiB `otadata` 逐字节回读通过。仅第二条选择记录序号 18 → 20，原版 `ota_0`（`94244d19`）和序号 13 保留。

首窗 23.05 秒仅一次 ROM 启动，无异常复位、crash 或 panic。ELF 匹配，MN7 三字“大小姐”与三个打断词、Wi-Fi、语音任务和问候预取正常。上次 `d3ff060e` 的重复启动未重现，根因未定。首窗未捕获待机电平，按要求停止并回报 PM，未发出 HTTPS 请求。电平与只读状态待核，实际自然道别和天气播报尚未测试。

独立审查 GO，净树 full 126/126、compat 19/19、frontend 12/12。详见 [A2 规格](../../openspec/changes/20261224-s31-farewell-and-weather/delta-spec.md)、[工时与验收](../../openspec/changes/20261224-s31-farewell-and-weather/tasks.md) 和 [隔离试烧、回读与现场待测项](../03_qa/bench/S31_voice_ux_sprint_a2.md)。

## Sprint A 与 A+ 历史试烧 `4cb72220`

- COM4 两份独立 16 MiB 备份逐字节一致。按 PM 裁定将 `ota_1` 从 Wave 4 `a2c6a8b9` 更新到 `4cb72220`，第二条选择记录由 14 更新至 16。原 `ota_0`（`94244d19`）和序号 13 完整保留。复位前全片与预期逐字节一致，APP 和第二条选择记录以外差异 0 B。
- 18:14（UTC+8）从 `0x520000` 启动，ELF 匹配。观察 26.03 s 无异常或重启，MN7 五字唤醒词和三条打断词正确。语音任务就绪，Wi-Fi 在线，问候预取成功。四次只读 HTTPS 指纹核验通过，`boot_id` 稳定，状态 `sleeping`，待机 15 s，复刻 ID 为空，音量 90、未静音。已确认系统时间达到预取要求，未直接观察 SNTP 成功回调。
- 独立复审 GO、越界核查通过。空目录净树 full 124/124、compat 19/19、frontend 12/12。专用 APP 4,022,320 B，占 OTA 76.7197%，兼容版余 4,384 B，与 Sprint A 持平。

- [Sprint A 规格](../../openspec/changes/20261224-s31-voice-ux-sprint-a/delta-spec.md)、[A+ 规格](../../openspec/changes/20261224-s31-custom-voice-id/delta-spec.md)与[A+ 任务实耗](../../openspec/changes/20261224-s31-custom-voice-id/tasks.md)
- [统一试烧、回读与启动证据](../03_qa/bench/S31_voice_ux_sprint_aplus.md)、[Sprint A 历史核验](../03_qa/bench/S31_voice_ux_sprint_a.md)、[使用指南](../02_specs/S31_Qwen_guide.md)与[现场清单](../03_qa/S31_field_checklist.md)

## 历史状态

2026-12-20（UTC+8）｜分支 `feat/s31-unified-engine`｜实板试用运行 `a2c6a8b9` 的 `ota_1`，原 `ota_0` 保留｜Wave 1 夹具基线 `389d25ab`，采集器 `0516188b`。

- [Wave 2](../02_specs/S31_wave2.md) 已由 PM 正式验收（`e182dd4a`），[验收记录](../03_qa/bench/S31_wave2.md)区分 Host、模拟存储及实板；统一引擎[架构定案](../02_specs/S31_wave1_architecture.md)已固化。
- [Wave 3](../02_specs/S31_wave3.md) 已由用户验收，研发离线内验完成：代码提交 `7ac43177`，档案提交 `9615831a` 净树空目录复编 fast 93/93、37 组 Host 137116 项，reviewer GO；兼容版 19/19、余 4352 B。专用版 3983248 B、OTA 75.97%、静态 DIRAM 120932 B，见[验收记录](../03_qa/bench/S31_wave3.md)。物理 USB、真实急停、声学及动态内存待 Wave 5。
- [Wave 4](../02_specs/S31_wave4.md) 离线研发内验完成，待 PM/用户验收；已授权试用烧录并完成启动检查，尚未完成实板验收。代码 cb984d60，说明修订 a2c6a8b9。净树空目录 full 124/124、compat 19/19。见[离线核验记录](../03_qa/bench/S31_wave4.md)。Wave 5 跨供应商双审和实板未启动。

- Wave 1 Auto-Suspend 实板复测 37/37 PASS，BDL 十项异常零改写，双工数字音频指标和同步写放大见[验收记录](../03_qa/bench/S31_wave1.md)。XIP 仅完成构建。独立 reviewer GO，QA 0 Err / 0 Warn。
- Wave 1 历史恢复后 16 MiB 全片与备份逐字节一致，活动槽为 `ota_0`、序号 13。复位后被动观察到应用进入并返回；原版本依据完整镜像比对，未观察到版本字符串。


- Wave 1 净树 fast 48/48 PASS，16 组 Host 共 119098 项检查，另有 11 项采集回放。见 [Wave 1 验收记录](../03_qa/bench/S31_wave1.md)。
- 前序产品候选 `a28d53ab` 净树 fast 47/47 PASS，EdgeCraft 真客户端 1025 B 经主机桥互通，独立 reviewer 复核 PASS。该候选尚未烧录。
- Wave 1 历史实板版本 `94244d19` 启动 QA 7/7。用户反馈听感“可以了”，仅代表现板主观体验，不代表客观声学指标或全面验收。证据 `.ci/qa-94244d19-fast.json` 与 `.ci/field-94244d19/`。
- 当时固定唤醒词“大小姐”，Qwen 3.8 单模型、三音色、本地档案和受限 Lua 技能。详见 [功能规格](../02_specs/S31_requirements.md) 与 [架构说明](../02_specs/S31_architecture.md)。
- [脚本目录与 CLI](../02_specs/S31_Lua_skills.md) 和 [控制协议](../02_specs/S31_control_protocol.md) 已整理。控制通道此前验证为主机模拟。专用版已链接原生 USB 驱动，本次仅完成物理 USB 只读检查。Wave 2 的 DATA、恢复与工厂镜像边界见其规格，未验证的新版本不得据此推断实板行为。
- Wave 2 代码提交 `7ef381a39587f11bee86a7d7b2d18e9fc08f9c6b`，基线 `cf678d69`，主实现 `aa3e08d3`。独立 reviewer GO，净树 fast 68/68 PASS、26 组 Host 共 123974 项；前端 12/12 PASS、1621 项。报告 `.ci/wave2-7ef381a3-fast.json`、`.ci/wave2-7ef381a3-frontend.json`。尚无 Wave 2 实板证据，最终双异构审计待后续安排。
- Wave 2 专用版离线镜像 3955104 B，占 OTA 75.44%，静态 DIRAM 117978 B。兼容版同源码工作树复建剩余 4336 B，后续改动须复核容量。工厂首装和已有板升级清单分离，升级不得包含 DATA。
- 待办按 [现场验收](../03_qa/S31_field_checklist.md) 完成未覆盖的边界与声学测量，风险见 [已知问题](KNOWN_ISSUES.md)。
- 禁止未经授权烧录、擦除、合主干或推送。升级前确认活动槽并备份校验，不记录凭据或敏感对话。
