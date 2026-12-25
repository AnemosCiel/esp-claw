# ESP-Claw 工程入口

开工先读[项目状态](Doc/01_project/STATUS.md)与[决策记录](Doc/01_project/DECISIONS.md)。S31 规格见 `openspec/changes/`、[功能需求](Doc/02_specs/S31_requirements.md)、[架构与模块职责](Doc/02_specs/S31_architecture.md)和[使用指南](Doc/02_specs/S31_Qwen_guide.md)；已知问题见[已知问题](Doc/01_project/KNOWN_ISSUES.md)。上游规范见 [.agents/upstream-guide.md](.agents/upstream-guide.md)。

## 研发准则（老板明确指示）

- **只做当前 ESP32-S31 专用版主线**：过时代码直接删除，过时功能直接放弃，一切以当前为准；不再维护 `compat` 旧兼容版、旧网页或旧版 NVS/配置回退保护。
- **快速验证、快速迭代**：日常开发默认增量编译 + 开启 `ccache`，只编 S31 专用版、只跑受影响的 1–2 组核心单测，禁止过度设计与防御性包装（目标 3–10 分钟闭环）；仅在合入主干/正式发版前跑一次全量门禁。
- **分工红线**：S31 Web 前端由 PM 维护；总监及研发聚焦固件、Lua 技能与测试，遵守对应 Skill 流程。

## 命令

- 日常快跑：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`（或直接增量 `idf.py build` + 定向单测）。
- 仅发版/合主干前全量：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode full`；结果见 `.ci/last-report.json`。
- 专用网页：在 `application/edge_agent/components/http_server/frontend_source/` 使用 `pnpm typecheck`、`pnpm build:realtime`、`pnpm test:realtime`。

## 硬约束

- 禁止直接在 `main`/`master` 开发或提交；合入主干、推送、烧录或擦除须用户明确授权。
- 在用板快速升级只刷专用 APP（确认活动 OTA 槽即可，不混用首装清单、不擦 DATA/NVS）。
- 保留 sparse-checkout；不得提交凭据或临时产物。
- DATA 可写路径通过 `claw_paths` 或 Lua `storage.get_root_dir()` 获取，不硬编码 `/fatfs`；SYSTEM 只读。
- S31 的 Qwen 音频独占 I2C0、I2S0、ES8311 和 PA；不要重复初始化或中断时钟。
