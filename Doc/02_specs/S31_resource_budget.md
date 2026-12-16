# S31 阶段 1 资源记录

## 连续对话候选 `a6cb7c48`（干净构建通过，实板待测）

干净 full 44/44 PASS，113.671 秒，Host 132364、UI 781+841，见 `.ci/qa-a6cb7c48-full.json`。专用应用 3,763,872 B，占单 OTA 槽 71.79%，余 1,479,008 B。静态 DIRAM 111,056 B，外置静态 PSRAM 23,712 B。干净 compat 19/19 PASS，115.562 秒，见 `.ci/qa-a6cb7c48-compat.json`。兼容应用 5,203,648 B，占槽 99.25%，仅余 39,232 B，静态 DIRAM 182,784 B。

相比历史 `a61fdd17`，专用应用增 6,960 B、兼容应用增 7,040 B，两版静态 DIRAM 均增 24 B。选定动态 PSRAM 申请估算待机 3,557,311 B、通话 4,392,907 B，均较历史值增 1,168 B。这是显式申请估算，不是实测堆水位或运行峰值。待机、唤醒、通话和结束后的最低空闲及最大连续块待实板测量。

`.ci/test_audio.log` 和 `tests/qwen_realtime/test_audio.c` 的合成稳定轨迹中，16/24 kHz 起播由 672 ms 降至 576 ms，插入 1072 ms 间隔无停顿。持续供音不足轨迹仍有 6 次停顿。该结果不代表云端网络或实板声学表现，现场 20 轮及体验目标待测。

## 人格档案资源预算（历史基线）

`qwen_profile/profiles` 为独立可变 QRP1 NVS 整体记录，候选结构 2364 B，包含版本和校验信息；这不是底层 Flash 实际占用量。写入前需至少 206 个空闲 NVS 条目，其中 128 个预留给 Wi-Fi、Qwen 和 TLS；空间不足时拒绝写入，不清空其他数据。共同人格补充最多 240 字节，三种音色各一条全局表达补充、每条 96 字节；每人关系 120 字节、情绪与陪伴 96 字节、每条记忆 96 字节，无单独称呼字段，均为 UTF-8 内容字节上限，不包含结尾符。档案请求上限 2560 B。损坏或未知版本不自动格式化。

人设页使用纯文字卡，不包含角色图。每次 WSS 会话的记忆去重过滤为 8192 bit（1024 B），极长且高频会话可能因过滤而保守跳过记忆写入，下次会话重置；此数值不是整体运行内存峰值。

基于 `5874e3fc` 的 dirty 工作区预检 `.ci/qa-soul-fast-text.json` 为 34/34 PASS，应用 3,756,912 B，占单 OTA 槽 71.66%，余 1,485,968 B；较未提交带图方案减少 31,264 B。静态 DIRAM 111,032 B、22.04%；MN7 一条唤醒词、三条打断词，六条应答合计 31,696 B。前端预检 `.ci/qa-soul-frontend-text.json` 为 12/12 PASS，通用与专用 gzip 分别 139,496 B、65,327 B。这些不代表最终干净构建或动态水位。

`a61fdd17` 干净 full 44/44 PASS、126.11 秒，应用 3,756,912 B、单 OTA 槽余 1,485,968 B，静态 DIRAM 111,032 B（22.04%），见 `.ci/qa-a61fdd17-full.json`。干净 compat 19/19 PASS、129.156 秒，应用 5,196,608 B（99.12%）、余 46,272 B，静态 DIRAM 182,760 B（36.28%），见 `.ci/qa-a61fdd17-compat.json`；兼容版空间余量较小。两版均核对 1 唤醒、3 打断及 6 段应答 31,696 B，专用与通用网页 gzip 分别 65,327 B、139,496 B。

选定动态 PSRAM 申请估算待机 3,556,143 B、通话 4,391,739 B；上版干净 `5874e3fc` 分别为 3,548,035 B、4,383,631 B。这些不是实测堆水位，动态水位须授权后在实板测量；记录待机、唤醒、连续会话和结束后的最小空闲量及最大连续块。

## 2026-12-15 实时语音专用方案

板卡配置为外部 16 MiB Flash 和 16 MiB PSRAM。Flash 保留原分区表与两个 5 MiB OTA 槽，专用构建不生成旧 SYSTEM、storage 文件系统镜像，旧分区和数据仍保留。首次安装镜像包含 bootloader、分区表、otadata 和应用。已有设备升级须根据活动槽制定写入方案，不能直接使用首装的 otadata 覆盖现有启动状态。

2026-12-16 带六条应答素材的 dirty fast `.ci/qa-momo-fast-voices.json` 为 32/32、Host 128411，应用 3738000 B / 5242880 B，静态 DIRAM 22.04%，QRA1 含头 31696 B。内嵌素材与 C 解码复听包的 SHA-256 一致，峰值未削波，信噪比 21.188–28.803 dB。此后更新了页面文案，最终资源与验收以匹配提交的干净 full/compat 报告为准，运行内存与听感仍须实板测量。下表为历史资源重整对照。

默认 `CONFIG_QWEN_REALTIME_ONLY=y`。通用 Agent、Lua、WebIM 不编入专用固件。关闭该选项可构建原通用配置，CI `-Mode compat` 对该配置独立构建。设备配置仍使用 NVS，原 Wi-Fi 驱动重复持久化关闭。旧配置无法安全读取时启用独立只读诊断热点，不写入配置或启动语音。

专用启动路径为 `realtime_main` → Wi-Fi 与授时 → HTTP 只读状态和 HTTPS 配置 → Qwen 离线唤醒与会话。配网、Key 配置、唤醒与对话等核心功能保留。配置命名空间在启动时选定，原通用 `app_config_t` 的 38 个字符数组共 6,560 B，其中 Wi-Fi 与 AP 的五字段为 1,296 B，专用结构仅保留这五字段共 213 B，属于启动和保存时的临时数据，核查见 `.ci/qa-a5329720-app-config-size.json`。Wi-Fi 字段缓冲分别为 33、65、34、65 B，其中多出的一字节用于识别非法超长输入。

`a5329720` 干净兼容构建 `.ci/qa-a5329720-compat.json` 18/18 PASS，耗时 284.078 秒，OTA 槽使用 97.95%，静态 DIRAM 使用 36.28%，生成六个镜像。下表基线为之前提交 `9a4a5151`，与当前兼容构建属于不同构建结果。

音频暂存、音频与上行任务栈、可外置的静态 BSS 优先使用 PSRAM。接收池在唤醒后按需分配，回到待机时释放。TLS 写入路径和 I2S DMA 所需内存留在内部。HTTPS 状态提供内部 RAM 与 PSRAM 的总量、当前空闲、最低空闲和最大连续块，运行峰值与静态链接数必须分别记录。

代码提交 `4dbde295` 的提交前 dirty fast `.ci/qa-rt-9-fast.json` 30/30 PASS，Host 127761。下表对比 `9a4a5151` 基线，最终数值以匹配 HEAD 的干净 full 报告为准。

| 项目 | 基线 | 候选 |
| --- | --- | --- |
| 应用 / 5 MiB OTA 槽 | 5,133,984 B（97.92%） | 3,691,104 B（70.40%） |
| 静态 DIRAM / 503,744 B | 182,760 B（36.28%） | 111,024 B（22.04%） |
| 外置静态 PSRAM BSS | 0 B | 23,712 B |
| 生成的 Flash 镜像文件合计 | 10,974,304 B（65.41%） | 3,723,296 B（16 MiB 的 22.19%） |

镜像文件大小减少不代表旧 Flash 分区已擦除或释放。按 AEC 帧长 N=256、唤醒帧长 W=512、播放环 16 秒估算，语音显式 PSRAM 常驻请求 3,547,987 B（16 MiB 的 21.15%），对话新增接收池 835,596 B，合计 4,383,583 B（26.13%）。播放环 768,000 B 对应 24 kHz 的 16 秒或 16 kHz 的 24 秒，回退播放环容量较小。这些数值不含静态段和分配器、网络、DSP 内部开销，也不是运行峰值。HTTP 栈 5,120 B 优先 PSRAM，必要时落内部。HTTPS 栈 12,288 B 和 I2S DMA 数据 12,288 B 使用内部 RAM，均另算。

离线 Edge 模拟在 375 与 1440 宽度下覆盖三个状态，6/6 通过，页面数值为模拟值，证据 `.ci/qa-rt-portal/check.log`。

[乐鑫官方板卡说明的 Part Number 表](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32s31/esp32-s31-function-coreboard-1/user_guide.html#hardware-reference)列出 ESP32-S31-Function-CoreBoard-1 使用 ESP32-S31-WROOM-3，标称 Flash 16 MB、PSRAM 16 MB。标称容量不能用作本固件运行时的空闲水位或连续可分配空间。

## 历史版资源与验证

2026-12-15 干净代码 `e57d693850ef1c4ea149434ca1eb9659e891592a`（树 `4eb717e01bfe944c08faa8cd11a0c2d7fbb0602c`）的 full 28/28 步通过，耗时 352.672 秒；ESP-IDF 6.1.1、目标 `esp32s31`，Host 1396/1396、UI 51/51。由空 build、sdkconfig 和生成板码重建，复用 managed_components；证据 `.ci/qa-clean-tx.json`。文档提交后重跑 full，交付以 `.ci/last-report.json` 中 PASS、`git_dirty=false` 且匹配当前 HEAD 的包为准。

| 项目 | 干净代码 full 测量 |
| --- | --- |
| 应用 bin | 2,696,768 B |
| `ota_0` 分区 / 剩余 | 5,242,880 B / 2,546,112 B |
| DIRAM | 173,320 / 503,744 B |
| LP SRAM | 60 / 32,768 B |
| 静态 PSRAM 段 | 无 |

## 历史版动态资源预算

以下为显式分配预算，不是运行水位；另有 ESP-SR、驱动、RTOS 控制块、TLS、WebSocket、JSON、传输与解码等开销，需实板测量峰值。

- 网络常驻 `buffers_t`：PSRAM 577,216 B；同版 ELF 的 GDB sizeof 证据为 `.ci/qa-clean-tx-elf-sizeof.txt`。
- 音频 PSRAM：播放 576,000 B、上行 8,192 B、参考 2 × (1,280 + N + 256) B；N 为 ESP-SR 运行时 AEC 帧长，N = 256 时合计 587,776 B。
- N = 256 时显式音频与网络 PSRAM 合计 1,164,992 B，不含其他动态分配。
- 内部显式任务栈：音频 10,240 B、网络 19,456 B、HTTP 8,192 B、HTTPS 12,288 B；PCM 暂存 3,328 + 6N B；I2S DMA 数据 12,288 B。

代码依据：`application/edge_agent/components/qwen_realtime/audio/qr_audio.c:374`、`application/edge_agent/components/qwen_realtime/audio/qr_audio_board.c:81`、`application/edge_agent/components/qwen_realtime/net/qr_net.c:503`、`application/edge_agent/components/http_server/http_server_core.c:78`、`application/edge_agent/components/http_server/http_server_qwen_tls.c:193`。运行动态峰值待实板测量。

## 达妮娅历史候选版预算（尚未现场测量）

首轮 `.ci/qa-daniya-fast-2.json` 为 dirty fast 报告，不能用于最终干净 full 验收。以下尺寸依据 `audio/qr_audio.c` 的 `initialize`、`allocate_playback` 和 `audio/qr_audio_dsp.h`，不能和上方历史版预算直接相加。

| 项目 | 候选版分配或策略 |
| --- | --- |
| ESP-SR MultiNet7 中文 | 仅 `da ni ya`，模型解压后 2,671,675 B，另需推理工作区 |
| 唤醒环 / 上行环 | 16 kHz 单声道 PCM16，分别 500 ms（16,000 B）、40 × 32 ms（40,960 B），上行满时丢最旧帧 |
| 播放环 | 按 24 kHz 分配 768,000 B，空间不足回退 576,000 B。24 kHz 对应 16 / 12 秒，16 kHz 对应 24 / 18 秒 |
| 默认参考环 | 2 × (1,280 + N + 256) B，N 为 AEC 帧长 |
| 音频任务栈 | 播放 4,096 B，麦克风 6,144 B，唤醒 12,288 B |
| 音色均衡（历史方案） | Serena、徐小俏各 25 个单精度系数。离线参考 F0 中位数为 258.4 Hz，两个历史候选分别为 251.8 和 251.3 Hz；不代表当前 Momo 候选的素材或音色验收 |

本次候选 ELF 的 GDB 记录见 `.ci/qa-daniya-final-elf-sizeof.txt`。下列字节数只计显式分配，不含分配器对齐与管理开销。

- `buffers_t` 占 PSRAM 849,828 B，已包含 `qr_session_t` 的 4,576 B。大播放环分配前后检查的 1 MiB 连续 PSRAM 是网络预留条件，不另计一次。
- 当 AEC 帧长 N = 256 时，参考环占 3,584 B。列出的 PSRAM 合计为 849,828 + 2,671,675 + 16,000 + 40,960 + 3,584 + 768,000 = **4,350,047 B**，小播放环下为 **4,158,047 B**。实际 N 每增加一个采样，参考环增加 2 B。
- `e44aeeb6` 之前该工作树 fast 的内部 RAM `struct qr_audio` 为 304 B，不能作为新增统计后的 sizeof。PCM 暂存区另计 3,328 + 6N + 2W B，其中 W 为 MultiNet7 运行时帧长。固定项为 512 个上行、384 个下行、256 个单声道和 512 个立体声槽位的 PCM16 样本。N 和 W 分别以 AEC 和 MultiNet7 启动日志为准。
- 音频三任务栈合计 22,528 B。网络收发及 WebSocket 任务栈合计 19,456 B。双向 I2S DMA 数据为 2 × 6 × 256 × 2 × 2 = 12,288 B，不含描述符。

以上未计入模型与 AEC 工作区、TLS、解压临时内存、队列、任务控制块及其他服务。仍需上板测量模型初始化、TLS 建连、连续对话及重连时的最小空闲堆、最大连续块和各任务栈余量。

## 下行采样率与恢复策略

Qwen 3.5 Omni Flash / Plus 请求 16 kHz 下行，Qwen Audio 3.1 默认按 24 kHz 接收。会话有有效格式回显时按回显值处理。播放以 16 ms 为一块，16 kHz 每块 256 个采样，24 kHz 每块 384 个采样，最终送至 16 kHz DAC。

历史 `26e73c74` 的四阶段恢复策略中，`qr_jitter_pull` 首播和首次欠载恢复均需 1280 ms 音频。再次欠载时，前 512 ms 内若已积累 1600 ms 则恢复，之后目标为 2160 ms。等待达到 2240 ms 后门槛降回 1280 ms。数据不足仍须等待，2240 ms 并非实际停顿上限。收到完成事件的短回复可直接播放。

## 合成重放结果

以下均为离线测试，不能替代真实 WSS、无线链路、音频设备和人耳验收。1072 ms 来自旧版实板的历史最大写入间隔，实验仅将其用作合成输入之一。

- `tests/qwen_realtime/test_audio.c` 与 `.ci/test_audio.log` 中，32.768 秒上行由 8 帧扩至 40 帧后，丢弃从 118/1024 降到 0/1024，周期性阻塞 2080 ms 时仍丢 208/1024。1.5 倍速下行约 36 秒时，峰值积压 12,992 ms，24 kHz 旧 12 秒环溢出，新 16 秒环未溢出。
- 持续慢网四种起始相位下，固定 1280 ms 基线每组停顿 7 次，最长 1904–2096 ms。中间方案固定恢复 2160 ms，停顿 5 次但最长 2944 ms。该历史策略在 16 / 24 kHz 均为每组 6 次，最长分别为 2256、2256、2416、2256 ms。各组首播时间与基线相同，总静音时间仍约 12.7–13.3 秒。
- `.ci/audio-recovery-lab/final.txt` 另以 500 个留组种子 × 2 个音色 × 5 种网络对照。慢网中从固定 2160 ms 到该历史策略（`burst`），每轮最长停顿的 P95 由 3297 ms 降至 2256 ms（3.30→2.26 秒），平均停顿次数由 3.47 升至 3.79。正常网络两者平均首播均为 1120 ms，未出现停顿。

### 同带宽下的采样率对照

`.ci/audio-recovery-lab/bandwidth.txt` 对每组使用 500 个配对种子、32 秒音频和 16 ms 时钟。假设服务端按音频进度的 0.94 倍时间生成并附加 0–48 ms 抖动，估算 Base64、JSON、WebSocket、TLS 和 TCP/IPv4 开销。16 / 24 kHz 平均负载分别约 44.43 / 65.89 KiB/s。

| 模拟下行 | 16 kHz 出现停顿的轮数 | 24 kHz 出现停顿的轮数 |
| --- | --- | --- |
| 50 KiB/s 稳定 | 0/500 | 500/500 |
| 50 KiB/s，另含 418、648、658、1072 ms 各一次中断 | 9/500 | 500/500 |
| 32 KiB/s 稳定 | 500/500 | 500/500 |

较低采样率可减少传输量，但在此假设下 32 KiB/s 对两种格式均不足。实际云端分包、协商结果、无线重传与并发上行会影响表现。

诊断增量 `.ci/qa-diag-elf-sizeof.txt` 测得 `struct qr_audio` 320 B、`qr_diag_t` 36 B，均为该次 ELF 静态尺寸，不是运行水位。`.ci/qa-diag-fast.json` 为 fast 24/24、主机断言 101311；`26e73c74` 干净 full 已通过，后续交付须以匹配固件 HEAD 的干净 PASS full 报告为准。

`26e73c74` 干净 full 32/32，应用 5,131,728 B，OTA 分区剩余 111,152 B，SHA-256 `efa3283505f705e551a3912e828a53812669d85203c0546b390f011f0d7884bc`，见 `.ci/qa-26e73c74-full.json`；空间余量有限。

## 24 kHz 慢网首播候选的 C 回放

仅新一轮 24 kHz 首次达到 1280 ms 音频时，去除首包后估算的到达速度低于实时的 82%，且容量与单调时间有效，才继续积累到 1600 ms 或等待 480 ms 截止，以先到者为准；回复完成即播。音频时长按播放器节拍，等待截止按单调墙钟，不能混为一谈。

`.ci/qa-slowprod/{prod.py,summary.csv,run.log}` 记录 36,000 对、72,000 次实际 C 回放，逐一验证 12,121,728,000 个样本。16 kHz 18,000 对每块播放时刻相同；24 kHz 中 3,235 条不超过 1280 ms 的完成回复即播，全部首播差为 0–480 ms。普通宽带稳态未触发。

24 kHz、2–12 秒的 12,000 对对照 `26e73c74`，卡顿率 27.07%→23.53%，累计静音均值 574.54→460.92 ms、P95 3744→2720.8 ms；首播均值 1898→2064 ms，总等待均值 2472→2525 ms、P95 5920→5456 ms。33.66% 的总等待增加，少数原本卡顿的回放次数增加。50 KiB/s、32 秒四次断流的 500 对全部卡顿，累计静音均值 12406→11745 ms。仿真不是实板听感或新版本 CI。

慢网首播候选 `.ci/qa-slowstart-fast.json` 为 dirty fast 24/24 PASS，Host 127241（audio 125565），前端仅包 verify。`.ci/qa-slowstart-elf-sizeof.txt` 测得 `struct qr_audio` 344 B、`qr_diag_t` 36 B、`qr_jitter_t` 72 B；常驻 `struct qr_audio` 较前增 24 B，PCM 分配不变。应用 5,132,032 B，增加 304 B，分区余 110,848 B；这些不是运行水位。

`82007d73` 干净 full 32/32、Host 127241、UI 280，372.953 秒，应用 5,132,032 B，余 110,848 B，见 `.ci/qa-82007d73-full.json`。后续唤醒原因候选 `.ci/qa-wake-cause-fast.json` dirty fast 24/24 PASS、Host 127335、96.907 秒，应用 5,134,000 B、余 108,880 B，DIRAM 182,760 B；`.ci/qa-wake-cause-elf-sizeof.txt` 的诊断结构 44 B，增 8 B，其余记录尺寸不变。均非动态水位，交付仍以匹配 HEAD 的干净 PASS full 为准。
