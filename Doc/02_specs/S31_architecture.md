# S31 专用版架构

Sprint A2 离线候选 `c90f9273`。纯 `end_conversation` 在关闭麦克风上行和云端 VAD、禁止后续工具的收尾态中发送工具结果并触发一次自由道别，8 秒兜底。已有音频时不创建第二轮。天气仅授予脚本与清单均和固件逐字节一致的内置技能。城市依次取调用参数、唤醒快照和 IP 定位，C 层仅连接固定 HTTPS 主机，独立限长缓冲、总预算 5 秒，取消与急停时撤销结果。Lua 负责天气码映射与口语摘要。旧 V2 预留区分配默认城市，配置大小不变。普通脚本无网络权限。升级会在已播种 DATA 卷补齐新增技能，保留用户修改和删除标记。

[Sprint A 与 A+](../03_qa/bench/S31_voice_ux_sprint_aplus.md) 仅在 `CONFIG_QWEN_REALTIME_ONLY` 或 `S31_WAVE4=1` 下扩展 [Wave 4](S31_wave4.md)。用户行为见[功能规格](S31_requirements.md)，实板版本见[项目状态](../01_project/STATUS.md)。

```mermaid
flowchart LR
  WEB[HTTPS 配网与人设] --> STORE[配置 NVS 与专用版档案 DATA]
  WEB --> PROBE[受限连接测试]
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
  CTRL --> SCRIPTS[脚本仓库 DATA]
```

| 层 | 代码和责任 |
| --- | --- |
| 服务调度 | `application/edge_agent/components/qwen_realtime/qwen_realtime.c` 负责服务生命周期及任务协作。 |
| 音频 | `audio/qr_audio*.c` 管理板级 I2S、采集和播放，`audio/qr_wake.c` 执行本地唤醒，`audio/qr_render.h` 处理末级增益和音量。S31 音频独占 I2C0、I2S0、ES8311 与 PA，时钟须保持。 |
| 会话 | `net/qr_net.c` 管理语音 WSS，`net/qr_probe.c` 负责独立自检，`net/qr_protocol.c` 处理入站事件、会话状态和工具，`net/qr_update.c` 生成出站 session.update 与提示词，`net/qr_greeting.c` 采集并验证候选问候。 |
| 配置 | `config/qr_config*.c` 和 `config/qr_profile*.c` 管理 NVS 配置及专用版 DATA 的手动用户与记忆；`net/qr_persona.c` 管理档案快照、降级与提交，会话背景由 `net/qr_update.c` 构造。 |
| 技能 | `lua/qr_lua.c`、`lua/qr_skills.c` 与 `lua/skills/` 提供受限、构建时打包的技能。共享脚本和库源码位于 `fatfs_image/storage/scripts/`，访问 DATA 时只补缺文件。USB CLI 可保存用户脚本及库，不自动执行或注册技能。 |
| 外部控制 | `main/realtime_lua_cli.c` 为 USB 适配器，`main/realtime_control.c` 管理会话，`main/realtime_control_platform.c` 提供共享后端，`lua/qr_script_store.c` 管理脚本仓库。 |
| 界面 | `components/http_server/http_server_qwen_api.c` 和 `frontend_source/` 承担 HTTPS API 与页面。 |

## 会话所有权与热加载

`qwen_rx` 负责连接建立与销毁、会话状态、事件处理、接收池和问候候选的发布或释放。`qwen_tx` 在 RX 通知后借用连接并读取音频上行，结束后发出 `tx_idle`。RX 必须等待 TX 空闲并结束回调，才能关闭连接和复用接收池。上电预取不启动 TX。

每次真实唤醒时，RX 在上次借用结束后执行 `qr_service_apply_wake`，从持久化配置更新基底音色、可选复刻 ID、VAD 和普通待机时长。音色改变时同步切换本地打断音并重置问候缓存，再读取档案、校验签名并允许播放借用。握手重试、同次唤醒重连或静默刷新均不切换配置。语音启停、端点与 Key 由启动配置决定。配置的预留字段兼容原有记录，旧零值读作 15 秒和空复刻 ID，HTTPS 待机时长只接受 10、15、30。复刻 ID 使用 V2 保留区的 257 B，总结构仍为 2,041 B。旧客户端省略字段保持原值，显式空串清空。

`qr_profile_save_web` 在原有档案写入保护内检查 `revision` 和实际变动。活跃期可更改 `soul`、任意音色的 `styles` 或两者。人物、记忆、激活槽变更须待机。成功保存后原子回读，记录待生效版本。记忆回执和取消重载按原规则同步人物和记忆，不覆盖当前唤醒的底色与语气。新唤醒按签名淘汰受影响的问候。

## 语音与问候

`net/qr_greeting.c` 在 PSRAM 临时持有候选 PCM，只发布完整且通用的问候，失败或取消时释放。`audio/qr_cache.c` 持有一条 PSRAM 缓存，按当前档案、人格、基底和完整实际输出音色验证。非空复刻 ID 优先于基底音色用于云端输出，语气仍使用基底卡。启动预取只发送所选基底语气及对应补充，不发送共同底色、人物、记忆或现场麦克风。音频任务播放时借用缓存快照，结束或中止后清除引用。RX 须在音频释放快照及 TX 退出后发布候选，不能将快照视为独立副本或提前覆盖缓存。保留这一时序耦合是为了安全复用 PSRAM，档案与音色耦合则防止错用问候。

运行时问候采用 16 kHz 单声道 PCM16，沿用 2 秒采集上限，超过 64,000 B 不发布，不写 DATA。内置三音色打断音仍用 IMA ADPCM。复刻音色使用既有 80 ms 短音，清空 ID 后下次唤醒恢复对应内置音色。`audio/qr_wake_input.pcm` 是只供上行使用的“大小姐”合成输入。MN7 专用词表只有该唤醒词和“等一下”“暂停”“停一下”。道别、退场和误唤醒纠正通过云端 `end_conversation` 工具描述与系统提示词引导，维持原参数和授权边界。

末级采用对称软限幅提升中小声段，峰值受原 35% 上限约束。DAC 与 AEC 参考使用完全相同的末级 PCM。PA 已开启且音源连续时，普通静音或音量归零先执行至多一帧 16 ms 渐弱，再排空 7 帧零并关闭 PA。首帧静音不启 PA，打断或写入失败立即关闭 PA。I2S 时钟保持连续。

## 重连、工具与连接测试

同次唤醒且端点一致时，RAM 最多保留最近三轮已确认对话。用户与助手各按 120 和 192 字节的 UTF-8 边界截取。`qr_update` 将工具定义和节选一起序列化，超过 `QR_UPDATE_CAP`（24 KiB）时先删除最旧一轮再构造。取消轮、工具内部回执和未确认内容排除，休眠时清空。

`net/qr_voice_job.c` 对仍有效且耗时超过 600 ms 的工具批次启用蓝色呼吸指示。故障红、配网橙、断网黄及手动灯光优先。完成或取消后撤销反馈，不提前开启上行。

`POST /api/qwen/test-connection` 复用北京端点校验。活跃会话或预取时返回繁忙，唤醒可以抢占探测。探测不借用语音接收池，使用独立 TLS 连接验证 WSS 升级及 `session.created` 后关闭，不验证复刻 ID 是否可用。探测预算 5.4 秒，预留 0.6 秒收尾，网页 6 秒中止等待。仅返回受控结果，不保存探测表单，不跟随重定向。

CI 的 Host 工件归入 `.ci/host/`，日志归入 `.ci/logs/`，统一报告为 `.ci/last-report.json`。

外部控制按连接创建独立会话，协议核心与接入层分离；当前仅 USB 适配器接通，UART、BLE、以太网和 Wi-Fi 为预留。共享工作区的命令由 S31 后端互斥锁串行化，每会话由单调用者驱动。协议和授权边界见 [控制协议](S31_control_protocol.md)。
