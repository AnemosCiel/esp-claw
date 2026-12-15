# S31 阶段 1 独立审查记录

- 日期：2026-12-15。独立原生 reviewer 对 `0aa3bf9a` 基线至暂存树 `72ce72e114c1c9cc9017de662ad1b2076e484a70` 的全部 78 个文件进行只读审查，结论通过；P0 / P1 / P2 各 0。核对依赖 ESP-IDF 6.1.1、WebSocket 1.8.0、codec 1.6.2。
- 审查对象为上述树的静态内容，不等于实板、运行时或其他后续树已验证。已审固件工作区 full 全量 QA 28/28 步通过，Host 1267、UI 51，耗时 371.656 秒；证据 `.ci/qa-https-workspace.json`，该工作区有未提交改动。功能分支尚未合入主干、未推送、未实板；交付以 `.ci/last-report.json` 中 `git_dirty=false` 且匹配本地 HEAD 的 full 包为准。
- 前期快审的 2 个 P1、3 个 P2 已修复并复审。复审覆盖 HTTP/HTTPS 服务任务栈、TLS 半帧超时、慢速大帧与并发上行、服务端主动 CLOSE 的原生上下文，以及音频故障的连续 3 次失败 / 8 次成功恢复。HTTPS 强制配置也已核查；`qwen_tx` 疑似泄漏经复核为启动一次的常驻任务。

## 证据与边界

| 范围 | 可追溯依据 | 限制 |
| --- | --- | --- |
| HTTP / HTTPS 栈及 HTTPS 配置 | `application/edge_agent/components/http_server/http_server_core.c:78`、`application/edge_agent/components/http_server/http_server_qwen_tls.c:193`、`application/edge_agent/components/http_server/http_server_qwen_api.c:137` | 静态审查；实板栈余量、证书交互待验证 |
| TLS 传输、并发与 CLOSE | `application/edge_agent/components/qwen_realtime/net/qr_net.c:165`、`application/edge_agent/components/qwen_realtime/net/qr_transport.h:1`、`tests/qwen_realtime/test_net.c:165` | 源码审查与 Host 模拟测试覆盖；实际网络时序、慢帧和主动关闭待实板 |
| 音频健康状态 | `application/edge_agent/components/qwen_realtime/audio/qr_audio_dsp.c:6`、`tests/qwen_realtime/test_audio.c:160` | Host 逻辑测试覆盖；I2S、麦克风和 AEC 故障注入及声学效果待实板 |
| 配置 UI 与身份 | `application/edge_agent/components/http_server/frontend_source/test/qwen.cjs:160`、`application/edge_agent/components/http_server/http_server_qwen_tls.c:111` | 页面模拟与源码检查不证明真实浏览器、物理串口和证书链路可用 |

现场待验项目见 [现场验收清单](../S31_field_checklist.md)。本记录不包含真实 Key、音频或用户转写。
