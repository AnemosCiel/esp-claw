# S31 专用版架构

需求见 [功能规格](S31_requirements.md)，现场状态见 [项目状态](../01_project/STATUS.md)。[Wave 4 专用版增量](S31_wave4.md) 处于离线研发内验、待 PM/用户验收，其中普通静音的渐弱及 DMA 零帧排空与打断立即关断分别处理。现板状态与验证结果以项目状态为准。

```mermaid
flowchart LR
  WEB[HTTPS 配网与人设] --> STORE[配置 NVS 与专用版档案 DATA]
  MIC[麦克风与本地唤醒] --> AUDIO[音频与 AEC]
  AUDIO --> NET[Qwen WSS 会话]
  STORE --> NET
  NET --> AUDIO
  NET --> LUA[受限 Lua 技能]
  NET --> CACHE[PSRAM 问候缓存]
  CACHE --> AUDIO
  LUA --> LED[D7 灯]
  CLIENT[外部控制器] --> ADAPTER[接入适配器]
  ADAPTER --> CTRL[控制会话]
  CTRL --> STORE[脚本仓库 DATA]
```

| 层 | 代码和责任 |
| --- | --- |
| 服务调度 | `application/edge_agent/components/qwen_realtime/qwen_realtime.c` 负责服务生命周期及任务协作。 |
| 音频 | `audio/qr_audio*.c` 管理板级 I2S、采集和播放，`audio/qr_wake.c` 执行本地唤醒。S31 音频独占 I2C0、I2S0、ES8311 与 PA，时钟须保持。 |
| 会话 | `net/qr_net.c` 管理 WSS，`net/qr_protocol.c` 处理入站事件、会话状态和工具，`net/qr_update.c` 生成出站 session.update 与提示词，`net/qr_greeting.c` 采集并验证候选问候。 |
| 配置 | `config/qr_config*.c` 和 `config/qr_profile*.c` 管理 NVS 配置及专用版 DATA 的手动用户与记忆；`net/qr_persona.c` 管理档案快照、降级与提交，会话背景由 `net/qr_update.c` 构造。 |
| 技能 | `lua/qr_lua.c`、`lua/qr_skills.c` 与 `lua/skills/` 提供受限、构建时打包的技能。共享脚本和库源码位于 `fatfs_image/storage/scripts/`，访问 DATA 时只补缺文件。USB CLI 可保存用户脚本及库，不自动执行或注册技能。 |
| 外部控制 | `main/realtime_lua_cli.c` 为 USB 适配器，`main/realtime_control.c` 管理会话，`main/realtime_control_platform.c` 提供共享后端，`lua/qr_script_store.c` 管理脚本仓库。 |
| 界面 | `components/http_server/http_server_qwen_api.c` 和 `frontend_source/` 承担 HTTPS API 与页面。 |

## 所有权与关键约束

`qwen_rx` 负责连接建立与销毁、会话状态、事件处理、接收池和问候候选的发布或释放。`qwen_tx` 在 RX 通知后借用连接并读取音频上行，结束后发出 `tx_idle`。RX 必须等待 TX 空闲并结束回调，才能关闭连接和复用接收池。上电预取不启动 TX。

`net/qr_greeting.c` 在 PSRAM 临时持有候选 PCM，只发布完整且通用的问候，失败或取消时释放。`audio/qr_cache.c` 持有一条 PSRAM 缓存，按当前档案、人格和音色验证。音频任务播放时借用缓存快照，结束或中止后清除引用。RX 须在音频释放快照及 TX 退出后发布候选，不能将快照视为独立副本或提前覆盖缓存。保留这一时序耦合是为了安全复用 PSRAM，档案与音色耦合则防止错用问候。

本地打断音和运行时问候使用 `audio/qr_adpcm.c` 的 IMA ADPCM 编解码。发送云端的合成昵称使用 `audio/qr_wake_input.pcm` 原始 PCM，不经过该压缩。音色标识集中在 `config/qr_voice.h`。

`qr_update` 独立构造出站 session.update 和提示词，解除协议模块与档案模块之间的相互依赖。网络调度保留对两者的协调，以保证会话和档案提交顺序。

CI 的 Host 工件归入 `.ci/host/`，日志归入 `.ci/logs/`，统一报告为 `.ci/last-report.json`。

外部控制按连接创建独立会话，协议核心与接入层分离；当前仅 USB 适配器接通，UART、BLE、以太网和 Wi-Fi 为预留。共享工作区的命令由 S31 后端互斥锁串行化，每会话由单调用者驱动。协议和授权边界见 [控制协议](S31_control_protocol.md)。
