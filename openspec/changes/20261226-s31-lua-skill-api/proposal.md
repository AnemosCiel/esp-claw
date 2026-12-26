# Proposal: S31 单文件 `--[[@skill]]` 技能体系与统一 Lua / C++ API 架构

- **Change ID**: `20261226-s31-lua-skill-api`
- **Status**: Approved by Boss (2026-12-26)
- **Target Branch**: `feat/s31-voice-ux-sprint-a`

## 1. 背景与痛点
当前 ESP-Claw S31 的脚本与技能系统存在三重历史包袱：
1. **双文件 + 编译期打包 + 逐字节信任锁**：每个技能必须拆成 `scripts/<name>.lua` 与 `skills/<name>.json`（由 `SKILL.md` + `pack_skills.py` 生成），且 27 KB 的 `manifest.c` 硬编码技能白名单与 Flash 逐字节比对，导致用户无法不改 C 源码热增具备硬件/联网能力的技能，APP 升级也易与 DATA 残留旧脚本脱节。
2. **两套割裂的 Lua 运行态与贫瘠 API**：后台 Fleet (`engine_caps.c`) 与语音 Voice (`qr_lua.c`) 各自维护 API 绑定，语音脚本甚至缺 `math`/`string`/`table`/`json`/`kv`/`http`，无法直接对接外部 API 或本地持久化。
3. **缺少在线热编辑与试跑闭环**：S31 专用 Web 控制台无技能管理页，改一行 Lua 都要绕回固件或 USB 工具。

## 2. 目标
1. **1 技能 = 1 个单文件 `.lua`**：彻底删除旧双文件体系（`skills/*.json`、`manifest.c`、`pack_skills.py`、逐字节信任锁），以文件头部 `--[[@skill { ... } ]]` JSON 块作为暴露给 AI 的唯一判据；无头脚本与 `lib/*.lua` 严格对 AI 不可见。
2. **统一声明式 C / C++ → Lua API 注册表（`claw_lua_api`）**：一处注册，Voice 语音技能与 Fleet 后台脚本共用，按 `@skill.caps` 权限位按需注入；首批提供完整 **Core + HW** 模块集合（基础安全库 + `json` + `require`、`sys`、`led`、`audio`、`timer`、`kv`、`net`、`fs`、`gpio`/`pwm`）。
3. **零编译热更新 + S31 Web「技能工坊」(`#skills`)**：HTTPS 提供 `/api/qwen/skills`、`/api/qwen/skill`、`/api/qwen/skill/run` 热管理与一键试跑接口；PM 同步在 S31 Web 控制台新增第 4 页 `#skills` 实现列表、编辑器、启停与即时试跑。

## 3. 明确不做（Non-Goals）
- **不保留任何旧双文件（`skills/*.json`）或旧 `SKILL.md` 兼容路径**（研发期删旧留新，彻底迁移内置技能为单文件 `.lua`）。
- **不修改 Qwen 音频硬件独占约束**：I2C0 (50/51)、I2S0 (52-56)、ES8311、PA (57) 与 WS2812 RMT (60) 永不开放给 `gpio`/`pwm`。
- **不向 Lua 暴露任何明文凭据**：百炼 API Key、高德 Key、Wi-Fi 密码仍由 NVS/C 层隔离保管，`net.weather()` 在 C 层代填高德 Key。
- **不引入第三方在线包管理器或外部 JS CDN 依赖**：Web 前端继续纯离线单文件 gzip 嵌入 APP。

## 4. 验收标准
1. 固件增量构建 0 Error / 0 Warn，OTA 占用维持安全余量（<95% 且 ≥262 KiB 空余）。
2. 旧双文件代码（`manifest.c`、`pack_skills.py`、`skills/*.json` 等）清理干净；所有内置技能迁为单文件 `.lua` 且实板唤醒可正常调用（高德天气、本地倒计时、观影双声守护、彩灯场景、设备状态）。
3. 通过 HTTPS `/api/qwen/skill` 与 Web `#skills` 页面新建/编辑/启停/试跑/删除单文件 `.lua` 技能，无需重编译或重启，下次喊 Sophia 即可调用新技能；无 `@skill` 头的脚本和 `lib/*.lua` 不会出现在 Qwen 工具列表中。
4. `net.http`、`kv`、`fs`（限 `DATA/user/`）、`gpio`/`pwm`（仅安全白名单引脚，越界引脚直接拒绝）在实板 `POST /api/qwen/skill/run` 试跑全部实证通过。
