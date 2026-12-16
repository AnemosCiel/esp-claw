# 项目决策（只追加）

## 2026-12-15：S31 Qwen Realtime 阶段 1

- 语音走独立 Realtime 链路，不包含 Function Calling；默认不开启、不预置 Key。
- ES8311 使用连续时钟和 16 kHz 立体声；云端 24 kHz 单声道先增益、跨块 3:2 转换，输出供 DAC 和软件参考。ESP-SR 2.6.2 使用独立 MR FD LOW_COST AEC，效果待实板验证。
- 保留通用 DashScope 默认地址；Qwen 3.8 必须由用户配置对应业务空间专属域名，否则提示错误且不连接。依据：[阿里云官方接入文档](https://help.aliyun.com/zh/model-studio/omni-realtime-websocket-access)；实现见 `application/edge_agent/components/qwen_realtime/config/qr_config.h:6`、`application/edge_agent/components/qwen_realtime/config/qr_config.c:48`、`application/edge_agent/components/qwen_realtime/qwen_realtime.c:76`。
- 配置持久化后重启生效；本地配置面默认无认证与 NVS 默认未加密，限制在可信隔离网络。首次全包写入前备份旧项目数据；烧录需明确授权。

## 2026-12-15：Qwen 配置改用独立 HTTPS

- HTTP 端口保留配网和状态；Qwen 配置仅接受 HTTPS，无明文降级。每台首次生成 P-256 自签证书，存储于 NVS `qwen_https/identity_v1`，后续读取同一身份；证书损坏或读取失败不静默替换。用户输入 Key 前比对浏览器与串口的 SHA-256 指纹，不一致或无法确认即停止。未增加管理口令，NVS 默认不加密，仍须可信隔离网络。
- 音频单路径连续 3 次失败进入故障，连续 8 次成功恢复；实际状态转换及故障注入待实板验证。实现依据：`application/edge_agent/components/http_server/http_server_qwen_tls.c:111`、`application/edge_agent/components/http_server/http_server_qwen_api.c:137`、`application/edge_agent/components/qwen_realtime/audio/qr_audio_dsp.c:6`。

## 2026-12-15：一阶段优先打通真实语音对话

- 一阶段验收改为：用户配置 Wi-Fi 和有效北京百炼 Key，一键保存并启用、自动重启后，实板听到一句话并播放对应且可辨认的语音回答；等待时长和音质可迭代。此前离线 QA 不能替代当前版本及实板验收。
- 新配置默认 `qwen3.5-omni-flash-realtime`、北京通用地址、Tina、`server_vad`；3.8 的业务空间专属地址保留高级配置，既有值不静默覆盖。协议参考：[接入文档](https://help.aliyun.com/zh/model-studio/omni-realtime-websocket-access)、[客户端事件](https://help.aliyun.com/zh/model-studio/client-events)。
- 从设备热点 HTTPS `/#qwen` 直接配置，无须通用向导；保存流程可能部分成功，失败时须核对已保存状态。真实硬件验证与匹配 HEAD 的干净 full 报告仍为待办。

## 2026-12-15：唤醒、声纹与本地交互候选

- 达妮娅离线唤醒后播放本地短音并进入连续聊天，空闲 30 秒退回待机；关机工具退回待机，GPIO60 灯控比例 64。均待实板确认。
- 声纹默认关闭，仅供语音筛选，不能作为身份鉴权。启用后严格等待云端注册成功；注册失效或失败需检查本人参考音频并重新唤醒。会话期间周围声音仍上传云端。
- 音色参考用户提供的 [视频](https://www.bilibili.com/video/BV1gYGv6DE9v/)，分析 411.2 秒及 21 个候选；`.ci/voice-qa/fit.json` 与 `scripts/voice_profile.py` 说明内置调音文件，非角色原声，不附音频。

## 2026-12-15 候选版配置兼容与音频恢复

- 普通默认 Serena，声纹默认徐小俏。仅 V1 同时匹配原北京默认地址、3.5 Omni Flash、Tina 和 `server_vad` 时在加载到 RAM 后改用 Serena。V2 显式选择保持原值。保存 V2 前保留旧版备份，旧固件不能读取 V2。
- 本地待机识别“达妮娅”，每次唤醒后首次会话就绪再播放提示音。说“关机”退回待机且不改变灯色。D7 最大分量超过 64 时按比例缩至 64。
- 3.5 Omni Flash / Plus 请求 16 kHz，3.1 默认按 24 kHz 接收，按有效回显决定下行处理。首播和首次恢复保持 1280 ms，重复欠载时动态调整恢复门槛，优先控制长停顿。合成对照及局限见[资源记录](../02_specs/S31_resource_budget.md)。

## 2026-12-15：最近一次对话诊断

- 既有 HTTPS `GET /api/qwen-realtime` 增加可选纯数值 `diagnostics`，手动刷新，不写 NVS、不含对话内容。物理唤醒清零，重连累计，休眠保留；首次成功就绪前 `output_hz=0`。各轮结算。

## 2026-12-15：24 kHz 慢网首播候选

- 新一轮 24 kHz 在首次达到 1280 ms 音频且去首包估算到达速度低于实时 82%、容量和单调时间有效时，最多再等到 1600 ms 或墙钟 480 ms 截止；回复完成即播。
- C 回放中 2–12 秒的 12,000 对卡顿率由 27.07% 降至 23.53%，总等待均值由 2472 增至 2525 ms，33.66% 对照的总等待增加。普通宽带稳态未触发；实板效果待验。

## 2026-12-15：唤醒原因诊断

- 最近一次对话新增 `wake_state` 和 `last_issue` 数值，沿用手动刷新及原统计。最近错误恢复后保留，待机与失败分开；重启丢失，不保存原始文本。普通离线唤醒与可选本人云端声纹筛选是不同步骤，现场待验。

## 2026-12-15：S31 实时语音资源规划

- S31 默认启用 `CONFIG_QWEN_REALTIME_ONLY`，保留配网、HTTPS 配置、离线唤醒与实时语音，通用 Agent、Lua、WebIM 和文件系统镜像不参与专用构建。兼容构建关闭此选项，仍需独立验证。
- 保持原 Flash 分区布局，保护原 SYSTEM 和 storage 数据。静态可外置段、音频和网络缓冲及适合的任务栈优先放 PSRAM，涉及 Flash 写入和 DMA 的路径按约束留在内部。收包池按唤醒会话分配并在待机释放。
- NVS 不兼容时保留原数据，无法安全读取配置时进入独立只读诊断热点。实际升级、异常恢复和内存水位待实板确认。


## 2026-12-16：实时模型默认值与运行状态（候选）

- 新出厂或空配置默认使用 `qwen3.8-omni-flash-realtime`；保留 V1/V2 既有配置、旧 3.5 模型选择及既定精确音色迁移，不自动改写既有模型。
- 3.8 快速配置填写与北京地域 Key 对应的业务空间 ID，生成北京专属 WSS；保留高级配置。更换主机不自动携带旧 Key，失败不自动回退模型。声纹服务仍使用 3.1。
- HTTPS `GET /api/status` 的 `qwen_model` 表示本次已启动服务实际采用的模型，待唤醒也显示；空串表示无运行服务，HTTP 或旧版可能没有该字段。网页应区分编辑中、已保存待重启和实际生效；该字段不是云端计费回执。
- 不承诺免费额度适用或计费结果，以控制台实际用量为准。开发期 fast 与前端验证已通过，最终须以匹配候选提交的干净 full、compat 报告复核；实板验收待完成，现场原版本尚未升级，升级须授权、备份并核对活动槽。

## 2026-12-16：Momo 配置与本地语音候选

- 新配置采用 3.8、Momo 和 `semantic_vad`；3.8 提供 Momo/Cici/Tina，3.5 提供 Momo/Tina。有效旧配置包括 V1 Tina/Serena 保持原值，取代上一候选的特定 V1 音色迁移，不自动切换账号或模型。
- 参考 EdgeCraft 的配置体验，保留旧网页兼容和 HTTPS 配置、手动扫描与网络模式选择，不移植监控。显示本次启动服务的运行模型，3.8 使用与 Key 匹配的业务空间。
- 本地 MN7 待机识别 `mo tu` / `mo mo`，播放期间仅由“等一下”“暂停”“停一下”触发打断，其他声音不上行；不启用单字“停”，不宣称独占人。三音色本地应答素材正在生成，待打包和核验。
- 声纹仍为可选，不建议用作背景音防护；预检不含最终素材，最终干净 full/compat、账单及实板体验待核验。旧板升级仍须授权、备份并核对活动槽。

## 2026-12-16：本地应答素材更新

- 已获授权生成并核听 Momo、Cici、Tina 各“在哦”“你说”六条，转换为 16 kHz 单声道 PCM16，QRA1 含头 31696 字节。上一条“素材正在生成”为当时状态。
- 正式 fast/full/compat CI 应强制校验六条，CI 离线；最终报告及实板播放仍待核验，旧音色低层保留 80 ms 提示音。

## 2026-12-16：素材预检及凭据处置

- 授权生成后的六条素材已进入 dirty fast 预检，结果见 `.ci/qa-momo-fast-voices.json`；最终验收以匹配提交的干净 full/compat 报告为准。
- 临时开发 Key 已删除，项目文档和仓库不保存凭据；设备未上板。
