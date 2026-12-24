# Delta Spec: S31 自然道别休眠 + 内置 Lua 当地天气技能

基准规格：`Doc/02_specs/S31_requirements.md`、`Doc/02_specs/S31_Lua_skills.md`、`Doc/02_specs/S31_wave4.md`、`openspec/changes/20261224-s31-voice-ux-sprint-a/delta-spec.md`。
仅作用于 S31 专用版（`CONFIG_QWEN_REALTIME_ONLY` / `S31_WAVE4=1`）。

## MODIFIED Requirements

### F1. 主动休眠（`end_conversation` 大模型自然道别收尾）

- 维持“仅由云端模型决策调用 `end_conversation` 结束会话、不新增本地离线休眠词”以及 `end_conversation` 相对同批其他工具的最高优先级。
- 收到 `end_conversation` 时，按本轮是否已产生音频分路径收尾：
  1. **本轮已有音频（`has_audio == true`）**：维持既有行为，等当前音频物理播放排空完毕后直接退回待机暗绿，不发起二次道别；
  2. **本轮无音频（`has_audio == false`，纯 `function_call`）**：
     - 固件回传该 `call_id` 对应的 `function_call_output`（告知已准备待机，请模型结合当前人设和刚才语境用一句简短自然的话向用户道别），并发送一次 `response.create` 触发大模型自由生成**非固定道别语音**；
     - 进入道别收尾态后：**锁定麦克风上行与云端 VAD**（不接收新发言、不重开待机窗口）、**禁止该道别轮次再次调用任何工具**、设置**有界兜底超时（例如 8 秒）**；
     - 当道别回复的音频物理播放排空完毕，或道别回复无音频结束、失败、取消、或兜底超时到达时，均立即标记 `ended_by_tool = true` 并优雅断开会话回待机暗绿（不断电、不关灯）。
- 同步微调 `qr_update.c` 中 `end_conversation` 工具描述与提示词，引导模型在退场时自然简短道别（不套固定模板、不追问、不声称断电）。

### F2-Config. 默认天气城市配置（可选，免重启热生效）

- 在专用版 `qr_config_t` 原 `reserved` 零填充区分配可选 `default_city[64]` 字段（保持 `sizeof(qr_config_t)` 与 V2 NVS 布局总大小完全不变；旧 NVS 零字节解码为空串，表示未固定默认城市、启用自动 IP 定位）。
- `default_city` 允许为空串；非空时须为合法 UTF-8 城市名（去首尾空白、长度限 1–63 UTF-8 字节、禁止控制字符/换行/URL 注入字符），纳入既有下次唤醒热生效机制（免整机重启）。
- 专用版 HTTPS `GET/POST /api/qwen-realtime` 与专用配网页新增可选“默认天气城市（可选，留空自动按 IP 定位）”输入框（旧客户端省略字段保留原值，显式空串清空）。

## ADDED Requirements

### F2-API. 受控只读天气底层 C API（仅内置可信天气技能可用）

- 为 S31 专用版隔离 Lua 沙箱提供专门的受控只读天气底层接口（例如 `device.weather(city)`），**严格限定仅内置可信天气技能可调用**，普通用户上传的脚本与技能不得调用，也不得借此访问任意外部 URL。
- C 层网络与安全约束：
  - **纯免 Key 公开接口**：天气与地理编码严格限定白名单 HTTPS 端点（Open-Meteo：`geocoding-api.open-meteo.com` 与 `api.open-meteo.com`）；当调用未指定城市且 `default_city` 为空时，仅允许调用单一固定受控免 Key 公网 IP 定位 HTTPS 端点（如 `ipwho.is`），解析失败或超限时清晰返回可恢复错误码供 Lua 引导用户；
  - **严格有界资源与隔离**：单次完整天气查询总墙钟预算有界（如 ≤ 5 秒，含定位/编码/预报，超出既有 100 ms 本地脚本上限但仅对受控天气调用放行独立网络预算）、HTTP 响应体严格限长防 OOM、不占用或破坏语音 `qr_rx_pool`、不中断 I2S0 音频时钟、响应语音会话取消或急停（epoch/cancel）尽快退出；
  - **脱敏与安全**：仅返回结构化安全字段（解析后的城市名、定位来源、实况温度/体感温度/相对湿度/风速/WMO 天气码、今明两天最高温/最低温/WMO 天气码），严禁把未转义远端原文或内部错误栈透传进提示词；
  - **Host 可测性**：C 层天气查询与 JSON 解析/URL 编码/WMO 映射需支持 Host 桩注入，确保无需外网即可全覆盖正常、默认城市、IP 定位、城市未找到、超时、超大响应、取消中断等边界单测。

### F2-Skill. 内置 Lua 技能 `skill_local_weather`

- 在 `application/edge_agent/components/qwen_realtime/lua/skills/local_weather/` 新增内置技能 `skill_local_weather`（随构建打包进专用版技能包，且可被 `list_skills` 列出）：
  - 参数为封闭 JSON 对象（`additionalProperties: false`）：可选 `city`（字符串，1–48 字节，省略或空表示查询当地天气）、可选 `day`（枚举 `"today"` / `"tomorrow"` / `"both"`，默认 `"today"`）；
  - Lua 脚本通过受控底层接口获取结构化天气数据，在 Lua 侧完成 WMO 天气码中文映射与口语友好摘要拼装（包含城市名、实时天气与气温、体感/湿度/风力以及当日/明日最高低温，严格控制在 `QR_SKILL_OUTPUT_CAP` 内）；
  - 当网络不可达、超时、城市未找到或自动定位失败时，Lua 返回明确、诚实的中文说明（如“未能自动定位当前城市，请告诉我具体城市名，或在网页里设置默认城市”），要求模型如实转述、不得编造天气；
  - 严格遵守工具总预算（`QR_TOOLS_MAX_BYTES = 8192`、`QR_UPDATE_CAP = 24 KiB`），并保留既有的用户技能槽位与工具执行 >600 ms 轻反馈机制。

## Hard Constraints & Out-of-Spec Guard

1. **`compat` 零退化**：所有新增 C 代码、Lua 技能与网页字段严格隔离在 `S31_WAVE4=1` / `CONFIG_QWEN_REALTIME_ONLY` 与专用前端内，`compat` 净树 19/19 PASS 且 OTA 剩余 ≥ 4,352 B，兼容网页 gzip 逐字节不变。
2. **专用版资源红线**：OTA ≤ 81%，`sizeof(qr_config_t)` 与 V2 NVS 大小不变；S31 音频独占 I2C0/I2S0/ES8311/PA 不断时钟。
3. **保留当前现场调测成果**：保持当前 3 字唤醒词“大小姐”及 `qr_wake.c` 待机麦克风电平日志不变。
4. **严禁越界（Out-of-Spec）**：禁止向用户脚本开放任意 HTTP/网络能力、禁止硬编码固定道别文案替代大模型生成、禁止触碰 Sprint B 声学驱动或打断算法、禁止未经授权烧录/擦除/合入/推送。
