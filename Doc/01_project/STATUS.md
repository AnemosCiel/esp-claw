# 项目状态

2026-12-19（UTC+8）｜分支 `feat/s31-unified-engine`｜实板恢复至原镜像 `94244d19`｜Wave 1 夹具基线 `389d25ab`，采集器 `0516188b`。

- Wave 1 Auto-Suspend 实板复测 37/37 PASS，BDL 十项异常零改写，双工数字音频指标和同步写放大见[验收记录](../03_qa/bench/S31_wave1.md)。XIP 仅完成构建。独立 reviewer GO，QA 0 Err / 0 Warn。
- 恢复后 16 MiB 全片与备份逐字节一致，活动槽为 `ota_0`、序号 13。复位后被动观察到应用进入并返回；原版本依据完整镜像比对，未观察到版本字符串。
- 统一引擎[架构定案](../02_specs/S31_wave1_architecture.md)已固化；[Wave 2](../02_specs/S31_wave2.md) 开发及验证中，[阶段证据](../03_qa/bench/S31_wave2.md)区分 Host、模拟存储及实板。Wave 2–5 已获连续推进授权，每波须经 PM 验收放行下一波；夹具不代表声学或产品终止路径验收。

- Wave 1 净树 fast 48/48 PASS，16 组 Host 共 119098 项检查，另有 11 项采集回放。报告 `.ci/last-report.json`。
- 前序产品候选 `a28d53ab` 净树 fast 47/47 PASS，EdgeCraft 真客户端 1025 B 经主机桥互通，独立 reviewer 复核 PASS。该候选尚未烧录。
- 实板版本 `94244d19` 启动 QA 7/7。用户反馈听感“可以了”，仅代表现板主观体验，不代表客观声学指标或全面验收。证据 `.ci/qa-94244d19-fast.json` 与 `.ci/field-94244d19/`。
- 固定唤醒词“大小姐”，Qwen 3.8 单模型、三音色、本地档案和受限 Lua 技能。详见 [功能规格](../02_specs/S31_requirements.md) 与 [架构说明](../02_specs/S31_architecture.md)。
- [脚本目录与 CLI](../02_specs/S31_Lua_skills.md) 和 [控制协议](../02_specs/S31_control_protocol.md) 已整理。控制通道验证为主机模拟，USB 产品物理适配待后续批次；Wave 2 的 DATA、恢复与工厂镜像边界见其规格，未验证的新版本不得据此推断实板行为。
- Wave 2 独立 reviewer、QA 与离线产品构建仍在进行，结果待回填；尚无 Wave 2 实板证据。工厂首装和已有板升级清单分离，升级不得包含 DATA。
- 待办按 [现场验收](../03_qa/S31_field_checklist.md) 完成未覆盖的边界与声学测量，风险见 [已知问题](KNOWN_ISSUES.md)。
- 禁止未经授权烧录、擦除、合主干或推送。升级前确认活动槽并备份校验，不记录凭据或敏感对话。
