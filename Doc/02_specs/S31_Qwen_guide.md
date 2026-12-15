# S31 Qwen Realtime 现场指南

> 阶段 1 软件实现及离线验收完成：干净代码独立只读审查和 full 全量 QA 通过；未发布、未合入、未推送、待实板联调。文档提交后重跑 full，交付以 `.ci/last-report.json` 中 `git_dirty=false` 且匹配当前 HEAD 的 PASS full 包为准。禁止将真实 Key、Wi-Fi 密码或敏感对话写入文档、日志或命令历史。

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

## 配置

1. 首次配网可用手机连接设备热点，默认名称形如 `esp-claw-XXXXXX`；实际 SSID、认证方式和页面 URL 以 115200 波特串口的 `Provisioning portal` 行为准。打开该 URL，在“Wi-Fi 设置”填写可信网络并保存、按页面提示重启；再接入同一可信网络访问设备。不要改变开发电脑的 Wi-Fi。首次向导的通用 LLM 步骤可点“跳过”，无需为 Qwen Realtime 填写通用 LLM Key；跳过不保存该步骤修改。依据：`application/edge_agent/main/main.c:478`、`application/edge_agent/components/http_server/frontend_source/src/pages/SetupWizardPage.tsx:1244`。
2. 配好网络后，在设备网页进入**系统设置 → Qwen Realtime**，打开该设备的 `https://<设备IP>/#qwen`。HTTP 的 80 端口保留配网和状态，拒绝 Qwen 配置接口；HTTPS 不可用时停止配置，不会降级到 HTTP。先在浏览器证书详情逐位比对 SHA-256 与开发板串口 `HTTPS certificate SHA-256` 输出；**不一致或无法确认即停止，不输入 Key**。开发板串口使用 UART0 或 USB Serial/JTAG，波特率 115200。自签证书会触发浏览器警告；证书 SAN 包含 `192.168.4.1`，用 STA 地址还可能出现主机名警告，必须独立比对指纹。
3. 每台设备首次生成自签证书，正常重启后继续使用同一身份；重新烧写或擦除 NVS 可能改变它，证书变化时须重新核对。没有额外管理口令，NVS 默认不加密；仅在可信隔离网络使用。默认关闭且无 Key。确认指纹后，Qwen 3.8 需对应业务空间的 Workspace ID 和 API Key：填入 ID 可自动生成北京地址，也可粘贴北京或新加坡的完整专属 WSS 地址。
4. 默认模型为 `qwen3.8-omni-flash-realtime`，默认字符串为 `wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime`，但该模型必须使用业务空间专属域名。以 [阿里云官方文档](https://help.aliyun.com/zh/model-studio/omni-realtime-websocket-access) 和实际控制台为准；北京地址格式：`wss://{WorkspaceId}.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime`。占位符不是凭据。
5. 开启并保存，**重启后生效**。读取时 Key 脱敏；空 Key 保留原值，显式勾选清除才删除；切换服务地址时需重新输入或清除 Key。损坏配置按页面提示重新填写。上行开始后持续采集并上传麦克风音频，串口转写可能含隐私。停用时关闭开关并保存、重启；需要删除密钥时勾选清除并保存、重启。
6. 状态可在页面或 `GET /api/status` 的 `qwen_state`、`qwen_reason` 查询；设置接口为 HTTPS `GET/POST /api/qwen-realtime`。无 Key 为 `unconfigured`；已启用、有 Key 但 Qwen 3.8 仍使用通用域名时为 `error`，提示专属地址且不发起连接。其余连接错误以状态及现场日志判断。音频路径连续 3 次失败报告故障，8 次连续成功恢复；现场表现待验。

接口实现见 `application/edge_agent/components/http_server/http_server_qwen_api.c:161` 和 `application/edge_agent/components/http_server/http_server_status_api.c:37`。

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
