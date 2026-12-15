# S31 阶段 1 资源记录

## 干净代码全量验证

2026-12-15 干净代码 `e57d693850ef1c4ea149434ca1eb9659e891592a`（树 `4eb717e01bfe944c08faa8cd11a0c2d7fbb0602c`）的 full 28/28 步通过，耗时 352.672 秒；ESP-IDF 6.1.1、目标 `esp32s31`，Host 1396/1396、UI 51/51。由空 build、sdkconfig 和生成板码重建，复用 managed_components；证据 `.ci/qa-clean-tx.json`。文档提交后重跑 full，交付以 `.ci/last-report.json` 中 PASS、`git_dirty=false` 且匹配当前 HEAD 的包为准。

| 项目 | 干净代码 full 测量 |
| --- | --- |
| 应用 bin | 2,696,768 B |
| `ota_0` 分区 / 剩余 | 5,242,880 B / 2,546,112 B |
| DIRAM | 173,320 / 503,744 B |
| LP SRAM | 60 / 32,768 B |
| 静态 PSRAM 段 | 无 |

## 动态资源预算

以下为显式分配预算，不是运行水位；另有 ESP-SR、驱动、RTOS 控制块、TLS、WebSocket、JSON、传输与解码等开销，需实板测量峰值。

- 网络常驻 `buffers_t`：PSRAM 577,216 B；同版 ELF 的 GDB sizeof 证据为 `.ci/qa-clean-tx-elf-sizeof.txt`。
- 音频 PSRAM：播放 576,000 B、上行 8,192 B、参考 2 × (1,280 + N + 256) B；N 为 ESP-SR 运行时 AEC 帧长，N = 256 时合计 587,776 B。
- N = 256 时显式音频与网络 PSRAM 合计 1,164,992 B，不含其他动态分配。
- 内部显式任务栈：音频 10,240 B、网络 19,456 B、HTTP 8,192 B、HTTPS 12,288 B；PCM 暂存 3,328 + 6N B；I2S DMA 数据 12,288 B。

代码依据：`application/edge_agent/components/qwen_realtime/audio/qr_audio.c:374`、`application/edge_agent/components/qwen_realtime/audio/qr_audio_board.c:81`、`application/edge_agent/components/qwen_realtime/net/qr_net.c:503`、`application/edge_agent/components/http_server/http_server_core.c:78`、`application/edge_agent/components/http_server/http_server_qwen_tls.c:193`。运行动态峰值待实板测量。
