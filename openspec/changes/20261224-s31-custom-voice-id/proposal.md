# Proposal: S31 专用版支持百炼自定义复刻 `voice_id`（Sprint A+）

- 变更标识：`20261224-s31-custom-voice-id`
- 基线分支与提交：`feat/s31-voice-ux-sprint-a`（`f451aacb`，继续在同分支追加以便统一试烧）
- 适用范围：仅限 S31 专用版（`CONFIG_QWEN_REALTIME_ONLY` / `S31_WAVE4=1`），严禁影响 `compat` 兼容版容量与行为

## 1. 背景与目标

阿里云百炼支持通过 `qwen-voice-enrollment` 将参考音频（例如 HachiMic 的预设音色或用户自录干声）复刻为绑定 `qwen3.8-omni-flash-realtime` 的专属 `voice_id`。当前固件音色白名单仅接受内置 `Momo` / `Cici` / `Tina`，无法传入复刻 `voice_id`。

本小需求在保留三款内置音色与全部 Sprint A 能力的基础上，为专用版增加可选的“百炼自定义复刻 `voice_id`”配置与免重启热生效能力，完成后与 Sprint A 一并进入实板试用烧录。

## 2. 变更摘要

1. **配置与持久化**：在专用版 `qr_config_t` 原 `reserved` 区域内新增可选 `custom_voice`（兼容旧 NVS 零值默认空串，保持 V2 结构体总大小不变），支持保存与清空。
2. **协议与人设协同**：`custom_voice` 非空时，云端 `session.update` 与开机预取使用 `custom_voice` 作为输出音色；人格语气与自定义表达补充仍沿用当前选定的内置基底音色卡（Momo/Cici/Tina）。
3. **问候缓存与打断提示**：PSRAM 滚动问候缓存签名改按“实际生效云端音色”计算，切换或清空 `custom_voice` 时于下次唤醒自动失效旧缓存并录制新音色；启用 `custom_voice` 时本地打断停顿不播内置三音色“你说”，回退到既有 80 ms 温和短音，避免声音串台。
4. **热生效与网页交互**：`custom_voice` 纳入 Sprint A 的下次唤醒热生效机制（免整机重启）；HTTPS 配置接口与专用网页新增可选输入框、合法性校验与当前/下次生效状态提示。

## 3. 明确不做（Non-Goals）

- **不在设备端实现音频上传或调用 `qwen-voice-enrollment` 复刻接口**（用户直接在电脑/百炼控制台或脚本完成复刻，仅将生成的 `voice_id` 填入设备网页）；
- **不新增或改动本地打包的内置音频资源（QRA2 / MN7）**；
- **不触碰 Sprint B 底层声学驱动（AFE / AEC / `qr_turn.h`）**；
- **不增加 `compat` 兼容版镜像体积**；
- **不执行未经授权的烧录、擦除、合入主干或推送远端**。

## 4. 验收标准

1. 独立 `reviewer` 复核 `GO` 且通过 Out-of-Spec 核查（无未批准锁机/拦截、无越界改动）。
2. 净树三联门禁全部通过：`scripts/ci.ps1 -Mode full`、`compat`、`frontend`，自有源码 `0 Error / 0 Warning`。
3. 专用版 OTA ≤ 81%；`compat` 保持 19/19 PASS 且剩余空间 ≥ 4,352 B（兼容网页 gzip 与基线逐字节一致）。
4. 补齐 `design.md`、`tasks.md` 及新增 Host/前端测试覆盖，更新项目档案与统一试烧清单。
