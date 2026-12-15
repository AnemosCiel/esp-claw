# ESP-Claw 工程入口

开工先读 [项目状态](Doc/01_project/STATUS.md)；决策读 [DECISIONS](Doc/01_project/DECISIONS.md)，风险读 [KNOWN_ISSUES](Doc/01_project/KNOWN_ISSUES.md)，需求架构见 `Doc/02_specs/`，验收见 `Doc/03_qa/`。上游工程规范全文见 [.agents/upstream-guide.md](.agents/upstream-guide.md)，并按需查阅 `.agents/design.md`、`.agents/docs.md`、`.agents/gotchas.md` 和 `.agents/spec/`。

## 命令

- 日常：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`
- 全量：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode full`；结果见 `.ci/last-report.json`。
- 固件需导出 ESP-IDF；在 `application/edge_agent/` 生成板级配置后使用 `idf.py build`。手工烧录须授权，使用 `idf.py flash monitor`。
- 网页：在 `application/edge_agent/components/http_server/frontend_source/` 使用 `pnpm build`、`pnpm typecheck`。

## 硬约束

- 禁止直接在 `main`/`master` 开发或提交；合入主干、推送、烧录或擦除须用户明确授权。
- 保留 sparse-checkout；不得提交凭据、临时产物。统一 CI 已存在时优先使用脚本和确定性报告。
- DATA 可写路径通过 `claw_paths` 或 Lua `storage.get_root_dir()` 获取，不硬编码 `/fatfs`；SYSTEM 只读。其他模块、资源所有权和测试要求依上游规范。
- S31 的 Qwen 音频独占 I2C0、I2S0、ES8311 和 PA；不要重复初始化或中断时钟。
