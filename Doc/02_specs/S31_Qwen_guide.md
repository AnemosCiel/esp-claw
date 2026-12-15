# S31 Qwen Realtime 现场指南

> 一页配置和自动重启已实现，实板对话待验收；既往 QA 不代表当前版本通过。交付以匹配当前 HEAD 且 `git_dirty=false` 的 `.ci/last-report.json` PASS full 报告为准。禁止记录真实 Key、Wi-Fi 密码或敏感对话。

## 链路与硬件映射

ESP32-S31-Function-CoreBoard-1 v1.0 的 Qwen 服务独占 I2C0、I2S0、ES8311 和 PA。ES8311 为 I2S 从机，音频工作时保持时钟运行，使用 16 kHz、16 位立体声。MCU 保留左槽麦克风采样，在内存中用延迟对齐后的播放参考填充右槽，组成 `MR` 输入。服务使用 ESP-SR 2.6.2 独立 MR FD LOW_COST AEC，默认参考延迟 80 ms，效果待实测。远端 24 kHz 单声道先应用增益，再跨块 3:2 转为 16 kHz。DAC 和软件参考使用同一份样本。

源码位于 `application/edge_agent/components/qwen_realtime/audio/`。在 `qr_audio.c` 中，第 301 行调用重采样，第 320 行写入 DAC，第 338 行写入参考环，第 229 行读取对齐参考，第 356 行创建 AEC。I2S 初始化见 `qr_audio_board.c:81`。内存估算见[资源记录](S31_resource_budget.md)。

| 信号 | GPIO / 地址 |
| --- | --- |
| I2C SDA / SCL | 51 / 50 |
| ES8311 I2C 地址 | `0x18`（7 位） |
| I2S MCLK / BCLK / WS | 52 / 53 / 55 |
| I2S DOUT / DIN | 56 / 54 |
| NS4150B PA 使能 | 57，高电平有效 |

映射依据：`application/edge_agent/boards/espressif/esp32_s31_coreboard1/qr_board.h:4`。参考时序与声学延迟要按实板及环境验证。

## 一阶段配置与验收

1. 首次使用手机连接设备热点，默认名称形如 `esp-claw-XXXXXX`，实际热点信息以串口为准；在可信隔离网络内使用串口 115200 查看热点信息与 `HTTPS certificate SHA-256`，打开 `https://192.168.4.1/#qwen`。在浏览器证书详情逐位核对 SHA-256 与串口指纹，不一致或无法确认即停止，勿输入 Key。自签证书会触发警告；证书变化须重新核对。无需经过通用向导，也不要切换开发电脑 Wi-Fi。
2. 在“配置 Wi-Fi 和语音对话”中填写 Wi-Fi 和有效的北京百炼 API Key，选择“保存、启用语音并重启”。若设备已联网，只需填写 Key；如仅需配网可选择“仅保存 Wi-Fi 并重启”。“高级设置 · 语音开关、模型与密钥”保留高级配置。
3. 默认使用 `qwen3.5-omni-flash-realtime`、北京通用地址、Tina、`server_vad`。Qwen 3.8 仍需配置对应业务空间专属地址；已有设置不静默覆盖。参考[阿里云接入文档](https://help.aliyun.com/zh/model-studio/omni-realtime-websocket-access)和[客户端事件](https://help.aliyun.com/zh/model-studio/client-events)。
4. 重启并联网后，对实板说一句话，听到与问题对应且可辨认的语音回答才算一阶段达标；允许等待较长、音质一般。当前尚未实板验证。失败时记录脱敏状态及现象，不记录凭据或对话内容。

未联网时页面先向 HTTPS `POST /api/qwen-wifi` 提交 `wifi_ssid`（1–31 字节）和 `wifi_password`（空或 8–63 字节），再提交 `/api/qwen-realtime` 并请求 `/api/restart`。这些请求不是事务，中途失败可能部分保存；按提示检查当前配置再重试。HTTP 不接受 Qwen 配置，HTTPS 不可用时停止。未增加管理口令且 NVS 默认未加密；仅可信隔离网络使用。启用后麦克风音频持续上传，日志可能含敏感信息。

## 交付及回家自行烧板

- 先获取最终 QA 通过的完整包与 SHA-256；本地脚本的包位于 `.ci/packages/` 对应目录或 zip，报告为 `.ci/last-report.json`。包名、摘要及最终结果以交付报告为准；本指南不预设已通过。
- 首次切换及写入 `ota_0` 前由获授权人员备份并验证完整 16 MiB flash，确认板型、串口和完整 `flash_args`；全包可能覆盖旧项目数据，旧 NVS 不保证兼容。此前 EdgeCraft 参考分区表在 `0x8000`、`factory` 在 `0x10000`，与新固件分区表 `0x9000`、`ota_0` `0x20000` 不兼容。首次切换使用核验后的完整包，禁止沿用旧偏移只写单个应用；无授权不得烧录或擦除。
- 从核验后的完整包解压目录，在 ESP-IDF Shell 人工执行：

  ```powershell
  python -m esptool --chip esp32s31 --port COMx --no-stub write-flash "@flash_args"
  ```

  `COMx` 替换为实际端口；以包内完整 `flash_args` 为准，不自行拼写偏移。烧后用串口监视器观察启动并核对证书指纹，再配置、重启，按 [现场验收清单](../03_qa/S31_field_checklist.md) 记录。工程内 `idf.py flash` 使用本地构建结果，不能视为已核验交付包。

## 当前边界

不含 Function Calling。网络断连、插话、播放抖动和 AEC 性能受设备及环境影响，未完成现场验证；遇失败记录脱敏状态、时间、复现步骤及日志，勿将连接成功等同对话验收通过。

协议参考：[阿里云客户端事件](https://help.aliyun.com/zh/model-studio/client-events)、[服务端事件](https://help.aliyun.com/zh/model-studio/server-events)、[Tim 的实时语音参考](https://zouchanglin.cn/post/07-10-esp32-s3-idf-qwen-omni-doubao-realtime/)。板级默认资源与串口选项见 `application/edge_agent/boards/espressif/esp32_s31_coreboard1/sdkconfig.defaults.board:1`，音频可调项见 `application/edge_agent/components/qwen_realtime/Kconfig:13`。
