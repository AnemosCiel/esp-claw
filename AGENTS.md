# ESP-Claw（ESP32-S31）

入口：[项目状态](Doc/01_project/STATUS.md) · [决策记录](Doc/01_project/DECISIONS.md) · [已知问题](Doc/01_project/KNOWN_ISSUES.md) · 规格见 `openspec/changes/`。

## 命令

- 固件编译：`powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`
- 专用网页：`application/edge_agent/components/http_server/frontend_source/` 下执行 `pnpm typecheck`、`pnpm build:realtime`。

## 硬红线

- 禁止直接在 `main`/`master` 提交；合入主干、推送、烧录或擦除须明确授权；在用板升级只刷专用 APP，不擦 DATA/NVS。
- 保留 sparse-checkout；不提交凭据或临时产物；S31 Web 前端由 PM 维护。
- DATA 可写路径通过 `claw_paths` 或 Lua `storage.get_root_dir()` 获取，SYSTEM 只读。
- Qwen 音频独占 I2C0、I2S0、ES8311 和 PA，严禁重复初始化或中断时钟。

## 按需技能

- 派活/快跑迭代：`pm-director-mode` · 实板实证：`rd-verify` · 核心新需求规格：`openspec-sdd` · 台架操作：`operate-mcu-bench`。
