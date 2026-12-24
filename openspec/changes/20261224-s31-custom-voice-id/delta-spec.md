# Delta Spec: S31 专用版百炼自定义复刻 `voice_id` 支持

基准规格：`Doc/02_specs/S31_requirements.md`、`Doc/02_specs/S31_wave4.md`、`openspec/changes/20261224-s31-voice-ux-sprint-a/delta-spec.md`。
仅作用于 S31 专用版（`CONFIG_QWEN_REALTIME_ONLY` / `S31_WAVE4=1`）。

## ADDED Requirements

### V1. 可选自定义复刻 `voice_id` 配置与校验

- 专用版配置 `qr_config_t` 在既有 `reserved` 零填充区分配 `custom_voice` 字段（最大有效长度 `256` 字符 + NUL，保持 `sizeof(qr_config_t)` 与 V2 NVS 布局完全向后兼容；旧 NVS 零字节解码为空串，表示不使用自定义音色）。
- 保留 `voice` 字段严格为内置三选一（`Momo` / `Cici` / `Tina`），作为未填 `custom_voice` 时的默认音色以及启用 `custom_voice` 时的性格/语气基底卡。
- `custom_voice` 允许为空串（清空即恢复内置音色）；非空时必须通过严格格式校验（对齐阿里云百炼自定义音色 ID 规则并防止 JSON 注入）：
  - 长度在 **`[8, 256]`** 个 ASCII 字符范围内；
  - 首字符必须为英文字母（`A-Z` / `a-z`）；
  - 其余字符仅允许英文字母、数字、中划线 `-` 或下划线 `_`；
  - 末字符不得为 `-` 或 `_`；
  - 首尾不允许含空白字符，超长或非法字符一律拒绝保存并返回受控错误提示（不落盘、不破坏已保存配置）。

### V2. 实际生效音色路由（云端会话、预取、缓存与打断音）

- 定义“实际云端输出音色”：`effective_voice = custom_voice[0] ? custom_voice : voice`。
- **云端 `session.update` 与开机静默预取**：
  - `session.voice` 与 `session.audio.output.voice` 均发送 `effective_voice`；
  - 系统提示词与预取指令中的语气风格（`style`）及用户自定义语气补充（`profile->styles[id]`）继续按基底内置 `voice`（Momo/Cici/Tina）选取，不因启用 `custom_voice` 丢失人设表达。
- **PSRAM 滚动问候缓存（`qr_cache`）**：
  - 缓存签名与初始化/热切换目标改为绑定 `effective_voice`（不再仅绑内置三选一）；
  - 启用、修改或清空 `custom_voice` 导致 `effective_voice` 变化时，必须于下次唤醒边界使旧问候缓存失效，确保绝不播放旧音色的问候，并在新会话/预取中自然采集新音色问候。
- **本地打断停顿提示音**：
  - 当 `custom_voice` 非空时，打断停顿不播放内置 Momo/Cici/Tina 的“你说”语音剪辑，自动回退为既有 80 ms 温和短音（`QR_CUE_SAMPLES`），避免内置人声与复刻人声串台；
  - 当清空 `custom_voice` 回到内置音色时，于下次唤醒边界恢复对应内置音色的“你说”剪辑。

### V3. 免重启热生效与 HTTPS / 网页交互

- `custom_voice` 纳入既有下次唤醒边界热生效机制（与 `voice`、`vad_mode`、`idle_seconds` 一致）：活跃会话期间保存不撕裂当前通话，于下次唤醒边界生效，无需整机重启。
- HTTPS `GET /api/qwen-realtime` 与 `POST /api/qwen-realtime`（及状态汇总字段）在专用版新增可选字段 `custom_voice`（旧前端不传该字段时保持兼容、不误清空既有 `custom_voice`；显式传入空串 `""` 时清空恢复内置音色），并清晰区分当前运行生效音色与已保存待下次唤醒生效音色。
- 专用版 HTTPS 配网页新增“百炼复刻音色 ID（可选）”输入框及清空/提示说明（提示需为当前北京业务空间针对 `qwen3.8-omni-flash-realtime` 复刻的 `voice_id`，留空则使用所选内置音色，保存后下次唤醒生效）；不要求用户手动重启设备。

## MODIFIED Requirements

- 放宽专用版 `qr_update.c`、`qr_cache.c`、`qr_audio.c` 与 `qr_config.c` 对云端输出音色的校验，使其接受经 V1 校验通过的 `custom_voice`，同时保留 `voice` 字段的内置三选一约束与 `qr_voice_id()` 枚举槽位顺序不变（不触发 QRP1/QRA2 迁移）。
- 更换模型主机域名时，网页应提醒用户确认 `custom_voice` 是否属于新业务空间（不静默篡改，允许用户手动清空或修改）。

## Hard Constraints & Out-of-Spec Guard

1. **`compat` 零退化**：所有新增逻辑严格限定在 `S31_WAVE4=1` / `CONFIG_QWEN_REALTIME_ONLY` 条件编译及专用前端内，`compat` 净树 19/19 PASS 且 OTA 剩余 ≥ 4,352 B，兼容网页 gzip 逐字节不变。
2. **专用版资源红线**：OTA ≤ 81%，`sizeof(qr_config_t)` 与 NVS V2 布局大小不变，`QR_UPDATE_CAP`（24 KiB）预算内无溢出。
3. **严禁越界（Out-of-Spec）**：禁止在设备端新增 `qwen-voice-enrollment` 上传/调用逻辑、禁止改动 QRA2/MN7 资源、禁止触碰 Sprint B 声学驱动或打断算法、禁止引入本 Delta Spec 未批准的锁机/拦截门槛。
