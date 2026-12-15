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
