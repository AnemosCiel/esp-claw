# ESP-Claw 工程入口

开工先读[项目状态](Doc/01_project/STATUS.md)。S31 专用版见[功能需求](Doc/02_specs/S31_requirements.md)、[架构与模块职责](Doc/02_specs/S31_architecture.md)、[使用指南](Doc/02_specs/S31_Qwen_guide.md)和[现场验收](Doc/03_qa/S31_field_checklist.md)。项目档案包括[决策记录](Doc/01_project/DECISIONS.md)和[已知问题](Doc/01_project/KNOWN_ISSUES.md)。上游工程规范全文见 [.agents/upstream-guide.md](.agents/upstream-guide.md)，并按需查阅 `.agents/design.md`、`.agents/docs.md`、`.agents/gotchas.md` 和 `.agents/spec/`。

## 命令

- 日常：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`
- 专用版全量：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode full`；结果见 `.ci/last-report.json`。
- 原完整架构兼容构建使用 `-Mode compat`，生成两套网页使用 `-Mode frontend`。
- 固件需导出 ESP-IDF，在 `application/edge_agent/` 生成板级配置后使用 `idf.py build`。手工烧录须授权，首装核对完整镜像清单，在用板先备份并确认活动槽后单独制定升级清单。
- 网页：在 `application/edge_agent/components/http_server/frontend_source/` 使用 `pnpm build`、`pnpm typecheck`。

## 硬约束

- 禁止直接在 `main`/`master` 开发或提交；合入主干、推送、烧录或擦除须用户明确授权。
- 首装镜像与已有板升级清单不可混用，升级前确认活动 OTA 槽并备份数据。
- 保留 sparse-checkout；不得提交凭据、临时产物。统一 CI 已存在时优先使用脚本和确定性报告。
- DATA 可写路径通过 `claw_paths` 或 Lua `storage.get_root_dir()` 获取，不硬编码 `/fatfs`；SYSTEM 只读。其他模块、资源所有权和测试要求依上游规范。
- S31 的 Qwen 音频独占 I2C0、I2S0、ES8311 和 PA；不要重复初始化或中断时钟。
