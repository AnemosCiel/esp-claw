# S31 Wave 4 离线核验与试用启动记录

记录日期为 2026-12-20（UTC+8）。ESP-IDF 版本为 v6.1.1。Wave 4 离线核验完成，待 PM/用户验收。已授权试用烧录并完成启动检查，尚未完成实板验收。Wave 5 跨供应商双审和实板尚未启动。此记录不代表发版或实板通过。现场项目见[验收清单](../S31_field_checklist.md)。

## 授权试用烧录与启动检查

用户明确授权试用烧录专用版 `a2c6a8b9`（3995376 B）。2026-12-20 13:57（UTC+8）完成烧录。烧前两份 16 MiB 全片备份独立采集且逐字节一致，分区表与构建一致。保留原 `ota_0`（`94244d19`，序号 13），仅写备用 `ota_1` 应用区 `0x520000` 和 otadata 第二扇区 `0x11000`（序号 14）。应用回读及复位前 16 MiB 全片与预期逐字节一致，其他区域未改。

复位后实测启动 `ota_1`，ELF 前缀 `b238930b` 匹配；约 20 秒观察窗口无异常或重启。语音任务启动、预取 published、Wi-Fi 已连接；使用本次启动串口证书指纹核验的 HTTPS 检查中，两次 status 和一次 volume 通过，boot_id 稳定，状态 sleeping，音量 100、未静音、saved=false。

原生 USB 首次请求由客户端报告 UnknownResult。未复位约启动后 22 秒重连成功。device.info、all status、diag 和目录查询完成，显示 6 个技能、9 个脚本、3 个库，采样丢帧、停顿、溢出均为 0。未操作控制或写档案。真实声学、急停、断电及动态压力验收均未完成。本记录仅证明本次试用启动检查，不代表用户验收或 Wave 5 实板验收。

## 新轮 full 核验

分支为 feat/s31-unified-engine。Wave 3 基准是 d23dd70f。代码提交是 cb984d602c03faa679450e7b86d623aad80b9148。a2c6a8b97a66a0cfa9c3e330e2752a2d25d0610c 仅修改 CI 生成的中英文包说明和权限提示。

| 项目 | 已核对结果 |
| --- | --- |
| 净树专用 full | 退出码 0，124/124，377.032 秒 |
| Host | 47 组共 186225 项，其中 Wave 4 为 10 组共 49109 项 |
| 网页 | 790 + 988 项 |
| 集成模拟 | 459/459，14 次正常启动，2 组对照，24 次模拟断点，3 组故障 |
| 专用 APP | 3995376 B，SHA-256 8922d4e3c69cb5af455c0d9f4318da3295649c399a5123f064a1de6106d7e801 |
| 离线核验包 ZIP | 3295723 B，SHA-256 cc6ded782cbdb211a5eee1eba30447ea0434f0f7dc6c90444e3437d34c50344b |
| 专用 OTA 分区 | 3995376 / 5242880 B，占 76.21%，剩余 1247504 B |
| 静态 DIRAM | 121148 B，较 Wave 3 增加 216 B |
| 静态 PSRAM | 23712 B |
| 距专用 OTA 81% 门槛 | 251356 B |
| APP 相对 Wave 3 | 增加 12128 B |

APP 路径为 [edge_agent.bin](../../../.ci/build-rt/edge_agent.bin)。核验包路径为 [ZIP](../../../.ci/packages/esp-claw-esp32s31-a2c6a8b97a-1797744722624892900.zip)。报告和 ZIP 均为本机 .ci 忽略产物，并非已发布版本。报告见[新轮 full 报告](../../../.ci/wave4-a2c6a8b9-full.json)及[集成报告](../../../.ci/wave4-a2c6a8b9-full-integration/report.json)。

| Wave 4 Host 分项 | 项数 |
| --- | ---: |
| memory | 357 |
| voice | 1538 |
| volume | 302 |
| audio | 42035 |
| light | 93 |
| fir | 3523 |
| http | 160 |
| persona | 324 |
| time | 318 |
| integration | 459 |

自有源码为 0 Error / 0 Warning。full 配置和构建各有 12 条 CMake/Kconfig 提示。两个网页测试各有一条 Node VM 实验性提示。这些提示不计入自有源码告警。静态 DIRAM 不能代替动态低水位。当前诊断不提供 PSRAM 最大连续块及逐任务栈 HWM。

两轮专用 APP 都为 3995376 B，逐字节相差 68 B。差异仅包含编译时间的 3 B、描述符 ELF 摘要 32 B、校验 1 B 和镜像尾部摘要 32 B。编译时间由 13:17:59 变为 13:30:56。两轮 bootloader 都为 20992 B，逐字节相差 35 B。差异仅包含编译时间的 2 B、校验 1 B 和尾部摘要 32 B。编译时间由 13:18:39 变为 13:31:39。其他代码及资源逐字节一致。

两轮新增 10 组 Host 原始日志、集成报告及两款网页 gzip 分别具有相同 SHA-256。已核对[解压后的离线核验包](../../../.ci/wave4-a2c6a8b9-full-unpacked/)。中英文说明已修正。RELEASE 清单及两个 flash 参数各仅有四项，不含 DATA、SYSTEM 和 NVS。upgrade_images 只有 edge_agent.bin，与报告一致。

## 新轮 compat 核验

兼容版从空目录完成构建，报告记录净树。结果为 19/19 PASS，退出码 0，耗时 279.875 秒。固件为 5238512 B，占 OTA 的 99.92%。剩余 4368 B，仅比 4352 B 硬线高 16 B。静态 DIRAM 为 183500 B。兼容 APP 的 SHA-256 为 94059e6c11d4e65db54b86d79f78f90c5eb602d36f96bffba9b083374bd0a99d。 两轮兼容 APP 均为 5238512 B，77 B 差异来自版本串 9 B、编译时间 4 B、ELF 摘要 32 B、校验 1 B 和尾部摘要 31 B，代码无差异。证据见[compat 报告](../../../.ci/wave4-a2c6a8b9-compat.json)。

自有源码为 0 Error / 0 Warning。配置阶段有 16 条提示。构建阶段有 3 条 Kconfig NOTE 和 1 条分区警告。专用和兼容两轮均从空目录运行。


## 前轮问题与复现环境

首轮 reviewer 发现普通静音渐变缺失的 P1 问题。修复后独立复核 GO，P0/P1/P2 均为 0。记忆提交确认后的模拟恢复检查曾使用错误的证据标签。修正标签后保留原有门槛。前轮兼容 dirty 余量为 4304 B，低 48 B。保留非 W4 老缓存循环后 dirty 为 4352 B，clean 为 4368 B。前轮 full 124/124，compat 19/19。详情见[前轮 full](../../../.ci/wave4-cb984d60-full.json)和[前轮 compat](../../../.ci/wave4-cb984d60-compat.json)。首轮包的旧文案不可作为交付包。

默认站两次 TLS 重置。失败证据为[第一次](../../../.ci/registry1-wave4-cb984d60-full.json)和[第二次](../../../.ci/registry2-wave4-cb984d60-full.json)。复核使用乐鑫中国镜像的临时进程变量。没有调整 TLS 或系统设置。依赖名称与版本保持一致。兼容依赖 97/97，专用依赖 16/16。参见[官方组件管理器配置](https://docs.espressif.com/projects/idf-component-manager/en/latest/reference/config_file.html)。

在已导出 ESP-IDF 的 PowerShell 中可按下列方式复现。执行前应准备隔离工作区。

```powershell
$env:IDF_COMPONENT_STORAGE_URL = 'https://components-file.espressif.cn'
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode full
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode compat
```
