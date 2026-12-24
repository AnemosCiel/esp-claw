# S31 语音体验 Sprint A 离线验收

2026-12-24（UTC+8），分支 `feat/s31-voice-ux-sprint-a`。本次通过独立复审和离线 QA，未进行烧录、擦除、合入或推送。[Wave 4 试用启动记录](S31_wave4.md)属于 2026-12-20 在 `ota_1` 启动的 `a2c6a8b9`，Sprint A 仍待实板验证。

## 审查结论

从 `5ccc386f` 切出分支，`198f4c79` 记录获批范围和设计，`26770e54` 完成 A1–A5 集成。W7 初审 NO-GO，唯一 P1 是活跃期也会拒绝底色和语气保存。按 PM 裁定修复后，独立 reviewer 对 `5ccc386f..bd32d450` 复审 GO。W8 净树候选为 `bd32d45025535d14839ee66c6b18756abea05898`，W9 仅更新文档。见[设计](../../../openspec/changes/20261224-s31-voice-ux-sprint-a/design.md)和[分项工时](../../../openspec/changes/20261224-s31-voice-ux-sprint-a/tasks.md)。

- **A1/A2** 仅通过云端描述和提示词覆盖道别、明确退场、误唤纠正及续聊负例，工具参数仍为空对象。专用版镜像内为 `qian wen da xiao jie` 和原三个打断词。兼容版保留三字词、旧单喊输入和网页。
- **A3** 核对旧配置、非法档位、普通 10/15/30 秒、成功灯控续答 8 秒与问句 30 秒优先。验证同端点最近三轮、超长中文与 24 KiB 总预算。工具执行超过 600 ms 的指示保留原灯效抢占和上行门控。
- **A4** 软限幅保留原 35% 峰值，覆盖满幅、对称、静音、16 ms 渐弱及 7 帧零排空。DAC 和 AEC 共用末级 PCM。问候改为 16 kHz 单声道 PCM16，2 秒、64,000 B 封顶，超长拒发。核对签名失效和借用归还顺序。
- **A5** 活跃期仅允许实际变更 `soul` 或三项 `styles` 中任意项，允许两类同时保存。人物、记忆和激活槽须待机，保留 `revision` 和原子回读。重连、取消及记忆回执不换当前底色和语气，下次唤醒生效并按签名淘汰受影响问候。连接自检覆盖繁忙、非法地址、超时、重定向和脱敏。
- **Out-of-Spec** 未新增本地休眠词、AFE NS/AGC、外部依赖或锁机门槛。AEC 延迟仍为 80 ms，`qr_turn.h` 打断确认帧不变。未改变 I2C0、I2S0、ES8311 和 PA 的独占关系。

## W8 独立 QA

ESP-IDF v6.1.1。先移走旧构建目录，确认 `.ci/build-rt`、`.ci/build-compat` 均不存在，关闭编译缓存。各轮使用 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode <模式>`，开始和结束均为同一干净提交，退出码均为 0。空目录和结束检查见 `.ci/sprint-a-bd32d450-start.txt`、`.ci/sprint-a-bd32d450-end.txt`。

| 模式 | 通过 | 墙钟（秒） | CI 内计时（秒） | 本地报告 |
| --- | ---: | ---: | ---: | --- |
| full | 124/124 | 361.750 | 361.422 | `.ci/sprint-a-bd32d450-full.json` |
| compat | 19/19 | 279.385 | 279.031 | `.ci/sprint-a-bd32d450-compat.json` |
| frontend | 12/12 | 33.282 | 33.031 | `.ci/sprint-a-bd32d450-frontend.json` |

Host 47 组共 247,080 项，其中 Wave 4 十组 109,964 项，包含模拟 DATA 集成 522 项。另有 Python 采集测试 11 项。full 和 frontend 分别完成类型检查、双版本构建以及通用 790 项、专用 1,287 项测试，每轮 2,077 项。两次网页结果不重复计入总数。

模拟 DATA 中，底色、语气、两者组合三例成功且各同步 3 次。关系、情绪陪伴、两组记忆、激活槽及过期版本六例均零写入、零擦除、零同步，前后哈希一致。证据见 `.ci/sprint-a-bd32d450-full-integration/report.json` 与 `.ci/sprint-a-bd32d450-verified.json`。

自有源码编译为 **0 Err / 0 Warn**。日志仍有非源码诊断，full 26 次（工程 USB 兼容补丁跳过 2、IDF Kconfig 12、组件检查 10、Node 2），compat 20 次（USB 补丁 1、Kconfig 12、组件检查 5、配置重试 1、OTA 将满 1），frontend 有 Node VM Modules 提示 2 次。ESP-IDF 缺少补丁目标 `usb_types_ch9.h`。每份 JSON 同名前缀的 `-logs/` 和 `-time.txt` 保留逐步记录和墙钟。

开发阶段默认组件站连接失败，未证实 TLS 根因。使用临时 `IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn`，未修改工程配置。开发复跑时链接器曾报告临时文件访问被拒，后续使用隔离临时目录，不跳过用例。

## 资源与兼容隔离

对比 Wave 4 净树 `a2c6a8b9`，该提交至 `5ccc386f` 仅有文档变更。两版 OTA 槽均为 5,242,880 B。

| 项目 | 专用版 | 兼容版 |
| --- | ---: | ---: |
| 应用（B） | 3,995,376 → 4,020,704（+25,328） | 5,238,512 → 5,238,496（−16） |
| 占用率 / 剩余（B） | 76.6888% / 1,222,176 | 99.9164% / 4,384 |
| 距硬线（B） | 距 81% 尚余 226,028 | 比 4,352 下限多 32 |
| 静态 DIRAM（B） | 121,148 → 121,188（+40） | 183,500（不变） |
| 静态 PSRAM（B） | 23,712（不变） | 0（不变） |

专用版语音常驻和会话 PSRAM 估算分别为 3,741,475 B 和 4,673,479 B，较 Wave 4 各增 48,140 B。其中问候缓存结构从 18,352 B 增至 65,852 B。估算不含所有运行期开销，堆水位、最大连续块和任务栈仍待测。

对照 `cb984d60` 保留的兼容 ELF，`.flash.text` 小 16 B。25 个语音和 17 个 HTTP 对象中，仅 `qr_audio_start` 有 9 处同长诊断行号变化。7 个抽查的专用功能符号均只在专用版出现。兼容 ELF 的 10 个符号大小差异均为 `dl_*`。两版既有依赖仅 `dl_fft` 解析版本从 0.8.0 变为 0.8.1。兼容版容量未退化，二进制哈希有所变化。详见 `.ci/sprint-a-bd32d450-compat-audit.json` 和 `.ci/sprint-a-bd32d450-compat-sections.json`。

## 产物 SHA-256

已逐项复算镜像、嵌入资源与 ZIP 内全部 10 个文件，核对 CRC、哈希表及发行清单。升级清单只含应用，首装清单不可直接用于在用板。

| 对象 | 路径 | SHA-256 |
| --- | --- | --- |
| 专用版 | `.ci/build-rt/edge_agent.bin` | `5a0422fd1d52af2efd12c69816629e4d942acd6adce99ab677991655d58660fa` |
| 兼容版 | `.ci/build-compat/edge_agent.bin` | `405e8410882b0083f0c2d6625c9cb7095fbf136dbc5bc3e74b0f21c466598f43` |
| 离线验证 ZIP | `.ci/packages/esp-claw-esp32s31-bd32d45025-1798098997870361400.zip` | `3ae5d5487d8eab7a74ab21d06c26f3494d76a07492560e56d23408497209416e` |
| 清单 | `.ci/packages/esp-claw-esp32s31-bd32d45025-1798098997870361400/RELEASE.json` | `b739b082a3536c1488476fa48c696ac60c6cb7fa77b8507f54ae341c636f8196` |
| 哈希表 | `.ci/packages/esp-claw-esp32s31-bd32d45025-1798098997870361400/SHA256SUMS.txt` | `0afd443e8914a2b467191b010dba14bee41a4c4539e4e55d25ccc39b26450117` |
| 五字 PCM16 | `application/edge_agent/components/qwen_realtime/audio/qr_wake_s31.pcm` | `5e0cdbe49b4bec44f70f5d9da3564c43d0c9be3528c70724b7f8d41b82975b7c` |
| 专用网页 | `application/edge_agent/components/http_server/frontend_source/dist-realtime/index.html.gz` | `6ca378af37509b0463a95efc09ea813f798bbb850745217f86efabbf3db24802` |
| 兼容网页 | `application/edge_agent/components/http_server/frontend_source/dist/index.html.gz` | `33d0b10498981aa15051d4db1889c5a50bcae47e5f53fc1dd05c496b243119bf` |

按 PM 指定，使用本机 Windows System.Speech / Microsoft Huihui 单次离线合成“千问大小姐”。首尾裁静音后保留 21,760 点，16 kHz 单声道 PCM16，1.36 秒、43,520 B，最小值 −21,744，最大值 19,575，RMS 2,749.135，饱和点 0。裁切记录见 `.ci/sprint-a-huihui-audit.json`。

## 待授权现场验证

实板唤醒与听感、实际回声及打断、静音和时钟时序、动态堆、真实百炼与弱网自检仍未验证。后续按[现场清单](../S31_field_checklist.md)另行授权。
