# Delta Spec: S31 WakeNet 10「Sophia」+ Lua 语义防误唤守护 + WIFI_PS_NONE 连网提速

基准规格：`Doc/02_specs/S31_requirements.md`、`Doc/02_specs/S31_architecture.md`、`Doc/02_specs/S31_Lua_skills.md`、`openspec/changes/20261224-s31-voice-ux-sprint-a/delta-spec.md`、`openspec/changes/20261224-s31-farewell-and-weather/delta-spec.md`。
仅作用于 S31 专用版（`CONFIG_QWEN_REALTIME_ONLY` / `S31_WAVE4=1`）。

## MODIFIED Requirements

### C1. 专用版待机唤醒引擎升级为官方 WakeNet 10「Sophia」

- **双模型打包与加载（仅 S31 专用版）**：
  - `pack_wake.py` 面向 S31 专用构建打包已安装的 `espressif__esp-sr/model/wakenet_model/wn10_sophia` 与 `multinet_model/mn7_cn`（MN7 词表仅保留 3 个播报打断词：`1,deng yi xia`、`2,zan ting`、`3,ting yi xia`，移除待机唤醒词）；`compat` 构建保持原 `mn7_cn` 四词包（`da xiao jie` + 三打断词）不变。
  - `qr_wake.c` 在专用版中同时持有 WakeNet 10 实例（`esp_wn_handle_from_name`，待机帧检测）与 MultiNet7 实例（播报期 `interrupt == true` 帧检测），仅运行同一套 16 kHz 单声道音频输入（若两者 `get_samp_chunksize()` 不同，在 `qr_wake.c` 内部做无阻塞帧适配，不改变上游 I2S/AEC 音频管线与 80 ms 延迟）。
  - PSRAM 模型解压上限由 3 MiB 适度放宽至 ≤ 4 MiB（仅专用版），容纳 `wn10_sophia` + `mn7_cn`。
- **单喊唤醒音频资产（仅 S31 专用版）**：
  - 按 PM 批准的离线方式（本机 Windows `System.Speech` 离线单次合成，不保存任何外部音色库），合成 16 kHz 单声道 PCM16 的 `"Sophia"` 单喊音频，裁剪首尾静音、校验零饱和与采样率后写入 `application/edge_agent/components/qwen_realtime/audio/qr_wake_s31.pcm` 并仅嵌入 S31 专用版；`qr_wake_input.pcm`（“大小姐”）保持原样供 `compat` 独占。
- **保留待机电平诊断与日志**：
  - 维持专用版待机阶段周期性输出麦克风电平日志（`standby_timeout bg=... recent=...` 或等效周期日志，确保现场可确认麦克风活跃），并记录 WakeNet 命中、当前阈值与守护态（`normal` / `strict`、首声/二声确认）事件。
- **专用版 OTA 容量门禁调整**：
  - 因引入 `wn10_sophia`（~806 KB）与 `mn7_cn` 并存且不改动既有 5 MiB 分区表，授权将 `scripts/ci_s31.py` 中仅面向 S31 专用版的 OTA 上限由 `81%` 调整为 **`95%`**（槽内仍保留 ≥ 262 KiB 安全余量），并同步更新 `verify_embedded_ack` / 唤醒模型校验以核对 `wn10_sophia` + MN7 三打断词 + `"Sophia"` 单喊 PCM。`compat` 容量下限（`≥ 4,352 B`）与全部检查严禁放宽。

### C4. 专用版 Web 唤醒词文案同步（由 PM 自行完成）

- 专用版三控制台 Web（`import.meta.env.MODE === 'realtime'`）的唤醒词文案由“大小姐”同步为“Sophia”，并在引导文案中简要说明可通过语音告知看电影/打电话/没叫你开启两声 Sophia 防误唤；
- **严禁**在 Web 界面新增手动“观影免打扰”开关或按钮；
- 通用兼容页（`dist/index.html.gz`）保持“大小姐”且与基线逐字节一致。

## ADDED Requirements

### C2. 内置可信 Lua 技能 `wake_guard` 与双声确认守护状态机

- **受控底层 C API（仅内置可信 `wake_guard` 技能可用）**：
  - 在 S31 专用版隔离 Lua 沙箱中新增受控原生函数 `device.wake_guard(mode, minutes)`：
    - `mode` 仅允许 `"strict"` 或 `"normal"`；
    - `minutes` 在 `"strict"` 下为可选整数，默认按技能传入值，固件侧兜底钳位在 `5..480` 分钟（`"normal"` 下忽略并清零计时）；
    - 返回结构化表 `{ mode, active, minutes_remaining, requires_double_wake }`；
    - **信任边界**：通过技能清单 `realtime.allow_wake_guard: true` 严格授权，仅内置可信 `wake_guard` 技能可调用；普通用户上传脚本或未授权技能调用一律失败关闭并返回 `"wake_guard_denied"`。
  - 状态仅驻留运行期内存（原子/锁保护供音频唤醒线程无阻塞读取），**不写入 NVS**、不改 `sizeof(qr_config_t)`（维持 2,041 B），设备重启自动回到 `"normal"`。
- **内置可信 Lua 技能 `application/edge_agent/components/qwen_realtime/lua/skills/wake_guard/`**：
  - 随构建打包进 S31 专用版内置技能包，可被 `list_skills` 列出，参数为封闭 JSON 对象（`additionalProperties: false`）：
    - `mode`（必填枚举：`"strict"` | `"normal"`）；
    - `reason`（可选枚举：`"media"` | `"call"` | `"false_wake"` | `"manual"`）；
    - `minutes`（可选整数：`5..480`）。
  - 默认时长映射在 Lua 中实现：`media`（看电影/电视/刷视频）默认 `120` 分钟、`call`（打电话/开会）默认 `30` 分钟、`false_wake`（没叫你/误唤醒）默认 `45` 分钟、`manual` 默认 `60` 分钟；用户明确说“看半小时/两小时”时优先采用 `minutes`。
  - 返回简明中文结果供大模型口语确认（例如：“已开启防误唤模式（120 分钟），期间提高唤醒门槛且需连喊两声 Sophia 才会唤醒” / “已恢复正常单次唤醒”）。
- **云端语义引导与自然退场（`qr_update.c`）**：
  - 在系统提示词中明确引导：
    - 当用户表达“我在看电影/电视/刷视频”“我在打电话/开会”“没叫你/不是叫你/误唤醒了”等语义时，调用 `wake_guard(mode="strict", ...)`，简短确认已开启需连喊两声 Sophia 的防误唤模式，并随即调用 `end_conversation` 结束对话退回待机（沿用 Sprint A2 自然道别与排空机制）；
    - 当用户表达“看完了/打完电话了/恢复正常唤醒”时，调用 `wake_guard(mode="normal")`。
  - 满载工具 JSON 保持 `≤ 8,192 B`，完整 `session.update` 保持 `≤ 24 KiB`。
- **固件侧防误唤守护执行机制（`qr_wake.c` + 纯 C 可测模块 `qr_wake_guard.h`）**：
  - 进入 `strict` 态时：
    1. **提高 WakeNet 10 阈值**：读取 `wn10_sophia` 初始默认阈值 `base = get_det_threshold(data, 1)`，调用 `set_det_threshold(data, strict_thresh, 1)` 提高识别门槛（安全钳位在 `[0.4, 0.9999]` 内，例如 `min(max(base + 0.08f, 0.85f), 0.95f)`，确保明显滤除电视人声同时真人清晰喊 Sophia 仍可命中）；退回 `normal` 或超时到期时调用 `reset_det_threshold(data)` 立即还原默认阈值。
    2. **两声唤醒确认窗口（2× Sophia）**：
       - 守护期内收到第 1 次有效 WakeNet 命中时：**不唤醒云端、不建连 WSS**，记录首声时间戳并开启 **6,000 ms 确认窗口**（带 **≥ 500 ms 防抖间隔**，防止单次发声/回声被连判两次）；可通过既有灯效接口触发一次轻量短脉冲反馈（不得阻塞音频循环或动音频时钟）；
       - 若确认窗口内未收到第 2 次命中，6,000 ms 后静默清零首声状态，实现零误唤；
       - 若在 `[500 ms, 6000 ms]` 内收到第 2 次有效命中，则清零首声计数并**正常放行唤醒**；
       - 放行唤醒并结束本次对话后，在未到期且未被设为 `normal` 前，回到待机仍维持 `strict` 守护态（避免看电影中途查一次时间就失效）。
    3. **自动到期**：超过设定 `minutes` 后，音频待机循环自动恢复 `normal` 态并 `reset_det_threshold`。

### C3. 会话期 `WIFI_PS_NONE` 连网提速（仅 S31 专用版）

- 新增轻量、引用计数保护的 Wi-Fi 性能态辅助接口（可 Host 桩测）：
  - 在 S31 专用版即将发起云端 WSS 建连（语音会话建连、断线重连及预取连接）前切换 `esp_wifi_set_ps(WIFI_PS_NONE)`；
  - 当所有需要高速链路的会话/预取结束并回到待机态（包含正常结束、超时、取消、错误退出）时，平衡释放引用并恢复 `esp_wifi_set_ps(WIFI_PS_MIN_MODEM)`；
  - 若当前 Wi-Fi 未就绪（如 `ESP_ERR_WIFI_NOT_INIT` / `NOT_STARTED`），仅记录非致命日志，不崩溃、不锁机、不影响 SoftAP/STA 配置；
  - 保留并记录连接/TLS/WS 耗时日志以便实板验证提速收益。

## Hard Constraints & Out-of-Spec Guard

1. **Web UI 所有权红线**：专用版唤醒词文案同步已由 PM 完成，研发/总监严禁修改 Web 源码、样式、路由或添加手动免打扰按钮。
2. **`compat` 零退化**：`compat` 净树 19/19 PASS、OTA 余量 ≥ 4,352 B、通用网页 `dist/index.html.gz` 逐字节不变、仍使用原 `mn7_cn` + “大小姐”。
3. **音频与硬件独占**：严禁破坏 S31 对 I2C0 / I2S0 / ES8311 / PA 的独占或中断音频时钟；不改 AEC 80 ms 延迟与 `qr_turn.h` 打断确认算法。
4. **严禁越界（Out-of-Spec）**：禁止新增 NVS 字段、禁止新增 Web 手动开关、禁止新增未批准故障码/锁机条件、禁止引入 AFE NS/AGC/VADNet 重构、禁止未经老板授权操作 COM4/烧录/擦除/合入/推送。
