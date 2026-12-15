# S31 阶段 1 资源记录

## 工作区全量验证

2026-12-15 已审固件工作区 `full` 28/28 步通过，耗时 371.656 秒；ESP-IDF 6.1.1、目标 `esp32s31`，Host 1267、UI 51。证据 `.ci/qa-https-workspace.json` 的 `git_dirty=true`；工作区数字不是正式发版数字。交付以 `.ci/last-report.json` 中 `git_dirty=false` 且匹配本地 HEAD 的 full 包为准。

| 项目 | 工作区 full 测量 |
| --- | --- |
| 应用 bin | 2,695,824 B |
| `ota_0` 分区 / 剩余 | 5,242,880 B / 2,547,056 B |
| DIRAM | 173,312 / 503,744 B |
| LP SRAM | 60 / 32,768 B |
| 静态 PSRAM 段 | 无 |

## 动态资源预算

以下为显式分配预算，不是运行水位；另有 ESP-SR、驱动、RTOS 控制块、TLS、WebSocket、JSON、传输与解码等开销，需实板测量峰值。

- 网络常驻 `buffers_t`：PSRAM 577,216 B。
- 音频 PSRAM：播放 576,000 B、上行 8,192 B、参考 2 × (1,280 + N + 256) B；N 为 ESP-SR 运行时 AEC 帧长，N = 256 时合计 587,776 B。
- N = 256 时显式音频与网络 PSRAM 合计 1,164,992 B，不含其他动态分配。
- 内部显式任务栈：音频 10,240 B、网络 19,456 B、HTTP 8,192 B、HTTPS 12,288 B；PCM 暂存 3,328 + 6N B；I2S DMA 数据 12,288 B。

代码依据：`application/edge_agent/components/qwen_realtime/audio/qr_audio.c:394`、`application/edge_agent/components/qwen_realtime/audio/qr_audio_board.c:81`、`application/edge_agent/components/qwen_realtime/net/qr_net.c:38`、`application/edge_agent/components/http_server/http_server_core.c:78`、`application/edge_agent/components/http_server/http_server_qwen_tls.c:193`。运行动态峰值待实板测量。
