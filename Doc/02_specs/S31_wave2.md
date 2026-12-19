# S31 Wave 2 实现范围与接口约束

离线研发内验完成，待 PM 核验放行下一波。本文描述本波约束和实现，验收证据以 [Wave 2 验证记录](../03_qa/bench/S31_wave2.md) 为准；[Wave 1 架构](S31_wave1_architecture.md)保留目标架构与历史测量。现板按 Wave 1 恢复证据为 `94244d19`，Wave 2 尚未上板。

## 范围与兼容

- 统一引擎管理四个 Lua fleet 实例、语音任务、安全终止与存储请求。音频仍由 Qwen 独占 I2C0、I2S0、ES8311 和 PA；引擎不重复初始化或中断时钟。
- 引擎通过 epoch 防止失效任务发布输出；Kill-All 先锁存并撤销工作，物理输出安全与任务退出均完成后才能确认静止或重新使能。Host 测试不证明真实外设停止时延。
- 本地档案接入 DATA。网络密钥等原有配置仍使用 NVS，不能把档案迁移视为全部配置迁移。旧网页接口只编辑可见的前四条记忆，保存时保留第 5–10 条。Wave 2 专用版从旧 NVS 的 QRP1 只读迁移并保留原记录，档案不可用时降级访客。原完整架构 `compat` 保持原档案行为，不能将专用版 NVS 只读结论套用到它。
- 旧网页的专用版每条记忆上限为 128 UTF-8 字节，`compat` 为 96 字节。专用版超过 `UINT32_MAX` 的 revision 使用十进制字符串传输，最多读到 `UINT64_MAX`；到达上限后不能继续递增保存。
- 既有控制协议和设备脚本接口保持兼容；目前 USB 控制通路仅有 Host 注入验证，原生 USB 物理接入和 20 轮、热技能清单归 Wave 3，语音记忆工具、完整网页、灯效及音量归 Wave 4，多模块联压归 Wave 5，均不计入本波验收。

## 控制帧与路由

每帧为一行 JSON，以换行结束。`fleet.command` 的 `params.parts` 是命令 UTF-8 字节的 Base64 分段，每段最多 120 字符，非末段必须为 120 字符。下例对应 `all status`，在 Host 已授权控制会话中可作为输入，状态值由运行时决定。

```json
{"request_id":"rt","v":1,"method":"fleet.command","params":{"parts":["YWxsIHN0YXR1cw=="]}}
```

例如正常未锁存时响应 `{"v":1,"request_id":"rt","ok":true,"result":{"latched":false,"quiescent":false}}`。同样封装下，`aW5zdGFuY2UgMSBzdGFydCBlY2hv` 对应 `instance 1 start echo`，需要 DATA 中存在 `scripts/echo.lua`。`aW5zdGFuY2UgMSBnZXQ=` 对应 `instance 1 get`，`aW5zdGFuY2UgMSBzdG9w` 对应停止该实例，`a2lsbC1hbGw=` 对应 `kill-all`，`YXJt` 对应 `arm`。`accepted` 只说明已受理，须查询状态确认完成。`kill-all` 先返回锁存状态，`quiescent` 另行反映安全输出和任务退出。

协议解析后，仅 USB 会话先尝试运行时命令，未识别的命令回落既有文件 CLI。其余传输不接入运行时 hook。当前 USB 会话经 Host 测试注入，不能据此宣称板上原生 USB 完成。独立 RX 快通道留待 Wave 3，当前不承诺拥塞下的物理停止时延。实现与测试分别见 `application/edge_agent/main/realtime_control.c`、`application/edge_agent/main/s31_runtime.c`、`tests/s31_wave2/runtime/test_runtime.c`。

## DATA 持久化与恢复

DATA 由单一存储 owner 串行处理；可写路径通过 `claw_paths` 或 Lua `storage.get_root_dir()` 获取，SYSTEM 保持只读。J0/J1 分别承载待提交意图及已提交记录，事务在相应边界同步；恢复时根据记录、文件和临时文件状态选择完成或回退。记录损坏或矛盾导致无法安全确定恢复结果时只读降级，不能自动格式化或删除用户数据。

工厂首装镜像由 `scripts/s31_factory/build.py` 使用 ESP-IDF 6.1.1 生成，包含初始脚本、技能清单、预分配 J0/J1 和种子标记。该镜像仅用于核对完整首装清单的新板；在用板升级前核对分区及活动 OTA 槽并备份校验，升级清单排除 DATA，不能将首装镜像套用到升级。已授权的 Wave 2–5 按逐波闸门推进，实板工作沿用备份与隔离策略。

只生成镜像的示例，要求已安装 IDF 6.1.1 Python 环境。命令不会烧录，输出文件名必须为 `storage_factory.bin`。

```powershell
& 'C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe' -B scripts/s31_factory/build.py --output .ci/wave2-factory/storage_factory.bin
```

每个 `(slot, script)` KV 域最多 16 个键，键名最多 32 字节且仅字母、数字和下划线，单值最多 1024 字节，值合计最多 4096 字节。成功变更后该域冷却 250 ms，完全相同的无变化写入不消耗冷却。取消在事务 PREPARE 前复查，已写暂存则清理并返回取消。PREPARE 可能已持久化之后无法承诺回滚，后续按日志完成或恢复。实现见 `application/edge_agent/components/data_store/include/data_store.h`、`application/edge_agent/components/data_store/kv/kv.c`、`application/edge_agent/components/data_store/txn/txn.c`。

专用版首次迁移先检查 DATA 档案及标记。已有有效档案但缺标记时补标记，不再次打开 NVS。缺档案且已标记时保持空访客，不重新导入。NVS 只读载入 QRP1 后先持久化档案再写标记，原 NVS 不删除。无效记录、I/O 或 DATA 不可用时保持访客并给出不含私人内容的诊断，例如 `qrp1_invalid`、`qrp1_io`、`data_unavailable`，见 `application/edge_agent/components/qwen_realtime/config/qr_profile_nvs.c`。

删除后的墓碑阻止自动迁移重新导入旧档案。用户显式保存经锁和 revision 校验后可以重建；无效的 QRP2 `active` 必须按整数规则拒绝，不能接受浮点舍入结果。工厂镜像预置种子完成标记，不预置 QRP1 迁移标记。

语音轮次在灯光发送前失效时阻止旧输出；发送过程中失效时由原发送者最多尝试两次补发黑帧。补偿失败保留待熄灯状态，供安全熄灯重试；驱动持续故障时不能保证物理灯熄灭，真实停止时间待实板验证。

事务故障注入和重新挂载属于 Host 模拟，不是物理掉电。写放大、同步耗时、磨损与恢复时延均待目标板测量；不能从 Host 耗时推断实板指标。

## 内存与任务配置

配置上限见 `application/edge_agent/components/engine/include/engine.h`，fleet 为四个 lane，每 lane 64 KiB，池预算 288 KiB；编译预算 96 KiB / 25 ms，单脚本源码上限 12 KiB。池统计不等于整机内存峰值，任务栈和分配器开销按实现说明另计。语音、存储和安全任务的静态栈大小、核与优先级为配置值，不是测得的栈余量；整机内存峰值、栈水位、运行时抢占与外设终止时延待实板核验。

四个 fleet VM 加一个 voice VM。voice 另有 128 KiB 堆预算、50000 指令及 100 ms 预算。编译每次只准入一个工作，接受入口及最多四个库，源码合计不超过 12 KiB，超内存或超时分别返回 `compile_memory` 或 `compile_timeout`。这些是限制，非实板性能保证，见 `application/edge_agent/components/engine/vm/engine_vm.c` 和 `application/edge_agent/components/qwen_realtime/lua/qr_lua.c`。

| 任务 | 核 / 优先级 | 栈配置 | 栈位置 |
| --- | --- | --- | --- |
| safety | 1 / 17 | 4096 B | 默认内部 RAM 分配 |
| voice | 1 / 4 | 32768 B | PSRAM |
| fleet | 1 / 3 | 32768 B | PSRAM |
| store | 0 / 4 | 12288 B | 内部 RAM |
| ctrl_cmd | 0 / 3 | 32768 B | PSRAM |
| qwen_rx | 未指定 / 6 | 8192 B | 默认内部 RAM 分配 |
| qwen_tx | 未指定 / 5 | 5120 B | 专用版 PSRAM |
| qwen_ws | 未指定 / 5 | 6144 B | 内部 RAM，活动时 |
| qr_play | 未指定 / 16 | 4096 B | 专用版 PSRAM |
| qr_mic | 未指定 / 15 | 6144 B | 专用版 PSRAM |
| qr_wake | 未指定 / 5 | 12288 B | 专用版 PSRAM |

栈配置依据 `application/edge_agent/components/engine/safety/engine_workers.c`、`application/edge_agent/components/data_store/data_store.c`、`application/edge_agent/main/realtime_lua_cli.c`、`application/edge_agent/components/qwen_realtime/net/qr_net.c`、`application/edge_agent/components/qwen_realtime/audio/qr_audio.c` 及开发 CI 资源统计。数值不代表运行时空闲空间。

fleet 完成一轮后喂 TWDT。若订阅失败，启动回滚已创建任务，引擎不可用。运行中喂狗失败则锁存 watchdog 故障、触发安全输出，之后不能通过 `arm` 重新使能。见 `application/edge_agent/components/engine/safety/engine_workers.c` 和 `application/edge_agent/components/engine/safety/engine_safety.c`。

实现依据包括 `application/edge_agent/components/engine/include/engine.h`、`application/edge_agent/components/data_store/txn/txn.c` 和 `application/edge_agent/components/http_server/http_server_qwen_api.c`。事务故障锁存见 `application/edge_agent/components/data_store/txn/txn.c`，旧网页保存循环见 `application/edge_agent/components/http_server/http_server_qwen_api.c`。

网络与存储输入应保持界限检查，错误和诊断避免暴露凭据或私人记忆。现有管理接口和自签名 HTTPS 的信任边界仍见 [已知问题](../01_project/KNOWN_ISSUES.md)。
