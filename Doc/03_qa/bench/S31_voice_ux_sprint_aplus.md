# S31 语音体验 Sprint A 与 A+ 统一试用报告

2026-12-24（UTC+8）｜分支 `feat/s31-voice-ux-sprint-a`｜统一试用固件 `4cb722205cfb34bca63626d663d163e9f7147df9`。独立审查和空目录 QA 通过。已获授权原位更新 `ota_1`，复位前全片比对、启动观察及只读 HTTPS 巡检通过。后续提交仅更新档案，未合入主干或推送。真人语音体验和百炼复刻音色仍待验收。

## 候选与范围

- [Sprint A](S31_voice_ux_sprint_a.md) 的代码基线为 `bd32d450`，其后至 `f451aacb` 只改档案。保留千问大小姐、云端退场、对话等待及三轮节选、软限幅、PCM16 问候、下次唤醒热加载和 HTTPS 测试连接。网页人设编辑在活跃期仅允许保存共同底色和语气补充，人物、记忆和激活槽仍限待机写入。
- [A+ 规格](../../../openspec/changes/20261224-s31-custom-voice-id/delta-spec.md)、[设计](../../../openspec/changes/20261224-s31-custom-voice-id/design.md)及[分项工时](../../../openspec/changes/20261224-s31-custom-voice-id/tasks.md)。`01903f6e` 定义范围，`762a9dbd` 接入配置、音色路由与 Host 测试，`4cb72220` 更新专用设置页和前端测试。
- 独立 reviewer 只读对抗审查 `f451aacb..4cb72220`，结论 GO，无 P0/P1。复核 `frontend_source/test/qwen.cjs` 第 810、834–851、899–904 行，已断言运行与待生效状态、换主机取消保留草稿、确认保留 ID。撤回补测建议，无遗留 P2。
- Out-of-Spec 核查通过。固件及网页增量限专用构建，未增加设备端复刻注册、参考音频上传、故障码、锁机或拦截条件。未改变 QRA2、MN7、打断算法、AEC 延迟、AFE 或外设时钟。

## 验收结果

| 项目 | 覆盖内容及证据 |
| --- | --- |
| 配置与旧档 | `qr_config_t` 仍为 2,041 B。V2 从偏移 1,783 借用 257 B，待机档仍在 2,040。旧零值为空，保留 V1 与退役模式保护。Host 检查 8 和 256 字符、7 和 257 字符、首尾规则、空白、引号、非 ASCII、控制字节，并确认非法请求不写入 NVS。 |
| HTTPS 与网页 | 省略保留，空串清除。设置页区分保存和运行快照，HTTPS 状态仅展示运行值。明文状态不带复刻 ID。等价地址不提示，换主机且启用复刻时须确认，取消保留草稿，确认后保留所填 ID。换主机仍须重新填写 Key。 |
| 会话与预取 | 使用真实 cJSON 解析两处输出字段，验证三种基底、语气补充和转义。正式会话和预取的 `session.voice`、`session.audio.output.voice` 都优先使用复刻 ID，语气均按内置基底选取。预取仅携带所选基底语气和对应补充，不带共同底色、人物、记忆、历史、工具或现场麦克风。256 字符 ID、十条满长记忆和三轮满长节选通过整包 24 KiB 哨兵检查。转义膨胀时沿用原裁减顺序。 |
| 缓存与打断 | 保存不改当前快照，重连沿用该快照。真实唤醒等待上次借用结束后按完整 ID、基底和档案匹配。覆盖只改末字符、清空、同值复用、切基底和借用释放。复刻回退 80 ms 短音，清空恢复选定基底的“你说”。 |

## P7 独立 QA

16:46:27–16:58:27。ESP-IDF v6.1.1。先移存开发构建，确认 `.ci/build-rt` 和 `.ci/build-compat` 都不存在。三轮使用 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode <模式>`。每轮首尾 HEAD 一致、工作树干净、退出码 0。网页由 Vite 清空输出目录后重建。三轮合计 155 步，零失败、零跳过。下表为 CI 内计时。

| 模式 | 通过 | 秒 | 原始报告 |
| --- | ---: | ---: | --- |
| full | 124/124 | 354.547 | `.ci/sprint-aplus-4cb72220-full.json` |
| compat | 19/19 | 268.328 | `.ci/sprint-aplus-4cb72220-compat.json` |
| frontend | 12/12 | 32.938 | `.ci/sprint-aplus-4cb72220-frontend.json` |

Host 47 组共 250,281 项检查，含 Wave 4 的 10 组 113,165 项及其中模拟 DATA 集成 522 项。另有 Python 采集回放 11 项。full 与 frontend 均通过依赖安装、类型检查、双构建、双测试及生成物一致性校验。每轮专用 1,335 项、通用 790 项，合计 2,125 项，不重复累计。集成报告见 `.ci/sprint-aplus-4cb72220-full-integration/report.json`，各模式逐步日志在同名 `-logs/`。

<details>
<summary>Wave 4 各组检查数和日志</summary>

| 模块 | 通过项 | 日志 |
| --- | ---: | --- |
| memory | 357 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_memory.log` |
| voice | 1,704 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_voice.log` |
| volume | 302 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_volume.log` |
| audio | 104,580 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_audio.log` |
| light | 101 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_light.log` |
| fir | 4,026 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_fir.log` |
| http | 249 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_http.log` |
| persona | 925 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_persona.log` |
| time | 399 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_time.log` |
| integration | 522 | `.ci/sprint-aplus-4cb72220-full-logs/test_wave4_integration.log` |

</details>

| 模式 | 自有源码 Err | 自有源码 Warn | 其他提示 | 分类 |
| --- | ---: | ---: | ---: | --- |
| full | 0 | 0 | 26 | USB 补丁跳过 2、IDF Kconfig 12、组件检查 10、Node VM Modules 2 |
| compat | 0 | 0 | 20 | USB 补丁跳过 1、IDF Kconfig 12、项目重新配置 1、组件检查 5、OTA 余量 1 |
| frontend | 0 | 0 | 2 | Node VM Modules 2 |

本轮仅在构建进程使用 `IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn`，沿用 Sprint A 可用镜像。未更改仓库或系统配置，未据此认定默认站发生 TLS 故障。关闭编译缓存，隔离临时目录，使用带 Corepack 的 Node 22.23.1 和 pnpm 10.34.10。

## 资源和隔离

与 Sprint A 留存产物同口径比较，单槽 5,242,880 B。余量为应用槽余量。

| 指标 | 专用版 | 兼容版 |
| --- | ---: | ---: |
| APP（B） | 4,020,704 → 4,022,320（+1,616） | 5,238,496（不变） |
| 占用率 / 余量（B） | 76.7197% / 1,220,560 | 99.9164% / 4,384 |
| 距硬线（B） | 距 81% 还可用 224,412 | 比 4,352 下限多 32 |
| 静态 DIRAM（B） | 121,188（不变） | 183,500（不变） |
| 静态 PSRAM（B） | 23,712（不变） | 0（不变） |

专用版问候缓存结构 66,112 B（+260 B），语音待机估算 3,741,735 B（+260 B），会话估算 4,673,739 B（+260 B）。这部分来自完整音色 ID 副本和对齐，未改变 2 秒 16 kHz 单声道 PCM16 音频上限。堆低水位和连续块仍待实测。

兼容网页与 `f451aacb`、留样文件及兼容 APP 内嵌网页逐字节一致。专用镜像内 MN7、QRA2、五字单喊 PCM 与 Sprint A 留存镜像逐字节一致。兼容版 25 个语音和 17 个 HTTP 目标文件的可分配段逐字节一致。最终 ELF 的可分配段仅编译时间和 Git 版本串共 11 字节有变化，符号大小未变。兼容 APP 哈希因此不同。抽查 5 个专用符号均只出现在专用 ELF。

## 统一试用产物

复算全部构建产物和 ZIP 内 10 项，检查 CRC、`SHA256SUMS.txt` 列出的 9 个成员、发行清单、包内外 APP 一致性。以下均为本机工作区相对路径。ZIP 为 3,319,115 B，保留首装材料。若后续重建覆盖 `.ci/build-rt`，仍可按下表的打包目录留样和 SHA-256 复核。在用板只按另行批准的升级清单操作，`upgrade_images` 仅列 `edge_agent.bin`。

| 对象 | 路径 | SHA-256 |
| --- | --- | --- |
| APP | `.ci/build-rt/edge_agent.bin` | `67b332e4cfeb2542250f2d326d826cb594f3b7882e0c57c4ebc1432ce75f4e4a` |
| ZIP | `.ci/packages/esp-claw-esp32s31-4cb722205c-1798102385853335400.zip` | `01d3764d570f3137a38e1780172cfe59869da6cf19fa4de02f8ea516fa472d83` |
| compat APP | `.ci/build-compat/edge_agent.bin` | `b5079147855528f28133c780938f0683b27a107c231470ee49c04a7499fd9080` |
| 兼容网页 | `application/edge_agent/components/http_server/frontend_source/dist/index.html.gz` | `33d0b10498981aa15051d4db1889c5a50bcae47e5f53fc1dd05c496b243119bf` |
| 专用 APP 留样 | `.ci/packages/esp-claw-esp32s31-4cb722205c-1798102385853335400/edge_agent.bin` | `67b332e4cfeb2542250f2d326d826cb594f3b7882e0c57c4ebc1432ce75f4e4a` |
| 专用网页 | `application/edge_agent/components/http_server/frontend_source/dist-realtime/index.html.gz` | `dde122901131376b3e47b418633ad5b2bb87052d3ec6bd71ae63786b8341e50d` |
| 包内发行清单 | `.ci/packages/esp-claw-esp32s31-4cb722205c-1798102385853335400/RELEASE.json` | `e64e007a24dc102ffdccbcd5986efdbf607b8c92b40dfeb1957e882cf7c5b4a9` |
| 包内哈希表 | `.ci/packages/esp-claw-esp32s31-4cb722205c-1798102385853335400/SHA256SUMS.txt` | `4494d9d43df522faf8848733207833de7c7ac1e55a4f2fc138c0ad606650fcc0` |

独立审查见 `.ci/sprint-aplus-4cb72220-review.json`，QA 复核见 `.ci/sprint-aplus-4cb72220-verified.json`。检查起止记录见 `.ci/sprint-aplus-4cb72220-start.txt`、`.ci/sprint-aplus-4cb72220-end.txt`。独立交叉核验见 `.ci/sprint-aplus-4cb72220-director.json`、`.ci/sprint-aplus-4cb72220-isolation.json`、`.ci/sprint-aplus-4cb72220-compat-elf.json`、`.ci/sprint-aplus-4cb72220-diagnostics.json`。CI 产物和证据留在本机，不提交构建目录或凭据。

## 2026-12-24 隔离试烧

### 烧前实测

18:00:07（UTC+8），通过 CP210x 串口 `COM4` 识别到 ESP32-S31 rev v0.0，Flash 16 MiB。使用 esptool 5.6.0 的 RAM 下载器隔离应用。实读 `0x9000` 处 3,072 B 分区表与候选构建逐字节一致，SHA-256 为 `46a6c00b7e1e00a9880e2c0dc458da5f1c33fe62d13ae838dfb8f944fa431024`。两个应用槽均为 5 MiB。

| 烧前对象 | 起址 | 核验结果 |
| --- | --- | --- |
| `ota_0` | `0x020000` | 与 `94244d19` 留样 3,877,040 B 逐字节一致。第一份选择记录 `0x10000` 序号 13，CRC 有效。 |
| `ota_1` | `0x520000` | 与 Wave 4 `a2c6a8b9` 留样 3,995,376 B 逐字节一致。第二份选择记录 `0x11000` 序号 14，CRC 有效。该槽已是活动槽，与 [Wave 4 实测](S31_wave4.md) 一致。 |

18:07:17 完成两次独立全片读取，每份 16,777,216 B，落盘后逐字节一致。两份文件均经独立复算，SHA-256 同为 `4747f61b634b42547170ef880143228ec2c9ed87a2aeacaad38aa5d510d64f4d`。备份仅留在本机受限目录 `.ci/field-4cb72220/`，文件名为 `backup-1.bin` 和 `backup-2.bin`。禁止公开或入库。脱敏核验摘要为同目录 `preflight.json` 和 `backups.json`。

### 原位更新与复位前回读

PM 核实活动槽差异后，明确批准在 `ota_1` 原位替换 Wave 4 试用版。保留 `ota_0` 和首扇区序号 13。未先切换到原版。按双槽规则 `(序号 − 1) % 2` 选槽，下一条仍指向 `ota_1` 的递增序号为 16。

- 18:09:10 再次核对板上分区、两份选择记录、两个镜像头和两份备份。构建 APP 与包内留样均为 4,022,320 B，SHA-256 与上表授权值一致。沿用同一下载连接写入 `0x520000–0x8f602f`，末扇区 `0x8f6030–0x8f6fff` 的 4,048 B 按备份原样保留。未执行首装清单或全片擦除。
- 18:10:48 应用及尾部逐字节回读一致，确认两份选择记录仍为原值后，仅改写 `0x11000–0x11fff`。回读整块 8 KiB `otadata` 与预期一致，序号 13 保留、14 更新至 16。两份 CRC 均有效。
- 18:14:23 完成复位前 16,777,216 B 全片回读。以备份为底，仅替换授权 APP 和第二条记录的序号、CRC，独立计算的预期与实读逐字节一致，全片 SHA-256 为 `395141f7f01f14d059f875040c26842b46aca500a2022ac04d23afa2b84d3858`。`otadata` 仅 5 B 改变。APP 和第二条选择记录之外差异为 0 B，覆盖 bootloader、分区表、NVS、第一条记录、PHY、完整 `ota_0`、`ota_1` 剩余区、SYSTEM、DATA/storage 和未分配区。此结论针对复位前的 Flash。

### 启动与只读巡检

复位后用 UART0 以 115200 baud 观察 26.03 s，仅一次 ROM 启动，未检出错误日志、看门狗、崩溃或重启。依据串口和镜像交叉核对版本。串口报告 `edge_agent 0.1.0` 和 ELF 前缀 `28a5168a5`，完整 ELF SHA-256 `28a5168a59ca1858ffa77ad19276b5ebed3960f96bd233eb0d073de492dfbd68` 与回读 APP 的描述符及构建 ELF 一致。`RELEASE.json` 的 `git_head` 和升级 APP 哈希对应净树 `4cb72220`。

| 复位后 | 串口证据 |
| --- | --- |
| 0.88 s / 1.12 s | 从 `0x520000` 加载应用，ELF 前缀匹配。 |
| 2.52 s | 取得本次 HTTPS 证书 SHA-256。下述每个请求均先核对完整指纹。 |
| 3.19 s / 3.20 s | MN7 唤醒词 `qian wen da xiao jie`，打断词 `deng yi xia`、`zan ting`、`ting yi xia`。AEC 帧长 512，延迟 80 ms。 |
| 4.14 s / 4.34 s | Wi-Fi STA 取得地址，语音任务启动，应用初始化完成。 |
| 7.25 s | 问候发布成功，`boot_prefetch=published`，预取耗时 2,418 ms。预取已通过联网及系统时间有效性检查。未出现 SNTP 启动错误，当前日志未直接报告本次 SNTP 同步回调。 |

18:14:54 完成四次独立 HTTPS GET，顺序为 `/api/status`、`/api/qwen-realtime`、`/api/qwen/volume`、`/api/status`。均在发送请求前比对串口指纹与对端 DER 证书 SHA-256，四次匹配，脱敏指纹为 `5d39684c…057121fc`。均返回 200。两次状态的 `boot_id` 一致，均为 `sleeping`，Wi-Fi 在线。待机保存值及运行值均为 15 s，状态、保存及运行中的复刻 ID 均为空，无待应用配置或重启要求。音量 90、未静音、`saved=true`，巡检未改写设置。

本轮独立复审已确认写入边界与失败阻断。启动和接口共 14 项检查通过。只保留脱敏事件和必要校验结果，未保存串口原文或 HTTP 响应体。局域网地址见本机摘要及 PM 回执。原生 USB 的 COM3 已有进程占用，未执行可选查询。COM4 已释放。脱敏证据在 `.ci/field-4cb72220/` 的 `write-start.json`、`app-verified.json`、`readback.json`、`boot.json`、`https.json` 和 `acceptance.json`。

## 现场试用范围

见[现场验收清单](../S31_field_checklist.md)。可直接喊“千问大小姐”开始真人试用。实际百炼空间的 ID 归属、复刻合成成功率、云端退场语义、拾音、响度、回声、打断、灯效和动态资源均待验证。网页测试连接只验证端点和鉴权。换空间时端点及 Key 须重启，建议先完成重启再验证该空间的复刻音色。设备不上传参考音频，不注册音色。

旧档升级和旧固件回退需要分别核对。旧 V2 的零填充可直接读成空 ID。Sprint A 旧固件会把非空 ID 所在的保留区识别成退役记录并停用语音。若计划回退，先保留备份，在 A+ 中清空 ID 并回读核对，再按另行授权的回退方案执行。
