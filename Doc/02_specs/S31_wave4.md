# S31 Wave 4：记忆、音量与状态反馈

状态：实施版，限专用版离线实现，功能受 `S31_WAVE4=1` 限定；最终验收以干净提交及独立 QA 证据为准。Wave 3 已由用户验收；Wave 4 未上板，Wave 5 实板及 PM 双异构外审尚未进行，不宣称听感、时延或硬件通过。项目状态见 [STATUS](../01_project/STATUS.md)。

## 记忆与档案

- 手动选择访客或三个用户槽；访客不能读取或写入私人记忆。专用版每个用户槽最多 10 条，每条 UTF-8 内容上限 128 字节，位置 `position` 为 1–10，空位保留。音色不决定身份，也不做声纹识别。
- `memory_manage` 只允许当前用户、当前轮次中经授权 VAD 与同一新鲜语音输入的 committed 事件绑定的一次新增、修改或删除。committed 是语音输入提交，不等待 ASR 文本；已知 ASR 失败等异常撤销授权。提示词要求不凭历史、电视、旁人、引用或预取发起，明确意图直接执行，不做二次反问。设备不具备声纹识别，固件无法保证区分用户与电视或旁人：误听仍可能错误写入。用户可在网页查看并删除记忆，不保存凭据。
- 修改或删除使用当前槽和 revision 生成的 32 个小写十六进制字符的不透明 ID；版本变化后须使用新表中的 ID。提交前复核槽、revision 和轮次，持久化并精确回读成功后才能确认；失败、冲突、取消或结果未知不得声称成功。网页编辑须处理冲突并重新加载，避免覆盖他人更新。
- HTTPS 新版表单读取和编辑十条：提交携带 `sourceSlot` 和十进制字符串 `revision`；响应的 revision 为十进制字符串。旧四字段仅兼容保存输入：服务端基于当前快照覆盖前四条并保留后六条；响应统一返回十字段和字符串 revision，不承诺旧网页可读回。缓存旧网页须刷新；为兼容旧客户端也接受安全范围内的旧数字 revision。

同一批次出现多个音量动作、多个记忆动作或动作调用 ID 冲突时整批拒绝；结束对话优先。流式事件与最终输出对同一调用的一致复现不视为重复动作。

代码依据：[档案容量](../../application/edge_agent/components/qwen_realtime/config/qr_profile.h#L22)、[授权](../../application/edge_agent/components/qwen_realtime/net/qr_protocol.c#L838)、[批处理](../../application/edge_agent/components/qwen_realtime/net/qr_protocol.c#L413)、[记忆 ID](../../application/edge_agent/components/qwen_realtime/config/qr_memory.c#L17)、[事务与回读](../../application/edge_agent/components/qwen_realtime/config/qr_profile_nvs.c#L356)、[HTTPS 兼容](../../application/edge_agent/components/http_server/http_server_qwen_api.c#L413)。实际语音误触和断电行为待实板验证。

## 音量和音频

系统工具 `set_volume` 及 HTTPS `GET` / `POST /api/qwen/volume` 使用 0–100 整数 `level` 和独立布尔 `muted`，变更即时作用于播放；`saved` 表示当前状态是否已持久保存，`false` 不可表述为已保存。无有效存档时，初次 GET 返回默认 `level=100`、`muted=false`、`saved=false`，此时不能声称正在等待落盘；POST 后才进行保存确认回读。设备将连续变化合并，稳定约 500 ms 后写入 DATA 的 `profile/volume.json`，失败会重试；写入前掉电可能丢失最近变化。

普通静音或设为 0 时，若 PA 已开启且仍是同一连续源，播放任务观察到后最多提交一帧 16 ms 渐弱，随后提交 7 帧零以排空 DMA，才关闭 PA；快速解除静音必须等排空完成。首帧静音不启 PA；打断和 I2S 写失败直接关断 PA。持续供给音频时钟，已提交 DMA 不可回改；这些帧数不是实际静音时延保证，须实测。实现依据：[渐弱](../../application/edge_agent/components/qwen_realtime/audio/qr_render.h#L22)、[排空与关断](../../application/edge_agent/components/qwen_realtime/audio/qr_audio.c#L1173)。

末级数字增益随音量平滑变化，100 对应不超过 35% 数字增益，DAC 固定 -2 dB；同一末级 PCM 用于播放及 AEC 参考。保留开机静默预取和 PSRAM 滚动问候，31 tap Q15 FIR 及 `interrupt_cached` 诊断仅为软件实现与计时信息，不证明实际声学效果。参见 [音量保存](../../application/edge_agent/components/qwen_realtime/config/qr_volume.c#L24)、[接口](../../application/edge_agent/components/http_server/http_server_qwen_api.c#L601)、[末级处理](../../application/edge_agent/components/qwen_realtime/audio/qr_render.h#L22)、[FIR](../../application/edge_agent/components/qwen_realtime/audio/qr_audio_dsp.c#L446)、[诊断](../../application/edge_agent/components/qwen_realtime/audio/qr_audio.c#L1265)。

## 指示灯与时间

优先级：故障红 > 配网橙 / 断网黄 > 手动灯光 > 播报紫 / 建连蓝 / 聆听青 / 待机暗绿。手动设置包括关灯，并锁存至下次本地唤醒；急停熄灯。前台会话在首音前的建连、等待回复、工具调用和续答显示蓝色；播放优先显示紫色。用户发声与媒体播放状态分别判断，开机预取和静默刷新不应误亮蓝；打断后依据当前状态恢复指示。RMT 发送超时需要清理并恢复发送状态，物理亮度、故障抢占和恢复需上板验证。参见 [会话指示状态](../../application/edge_agent/components/qwen_realtime/net/qr_voice_job.c#L91)。参见 [指示灯选择](../../application/edge_agent/components/qwen_realtime/qr_indicator.c#L57)、[RMT 发送](../../application/edge_agent/components/qwen_realtime/qr_light.c#L72)。

专用版使用阿里 `ntp.aliyun.com` 与腾讯 `ntp.tencent.com` 两个 SNTP 服务器，设置 `TZ=CST-8`；未成功同步时不可把时间当作可信当前时间。参见 [网络授时](../../application/edge_agent/main/realtime_main.c#L75) 和 [时区](../../application/edge_agent/main/realtime_main.c#L188)。

## 待最终核对

1. 以最终干净提交和 QA 证据复核新旧表单并发冲突、完整持久化及故障路径。
2. 独立 QA 汇总离线构建和受影响回归结果，并核对正式 CI 报告；本页不预填通过结果。
3. Wave 5 经授权后按[现场清单](../03_qa/S31_field_checklist.md)验证音量、灯、记忆、误触、掉电恢复和声学；合入主干及外审仍按项目门禁执行。
