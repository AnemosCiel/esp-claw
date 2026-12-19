# S31 Wave 2 验证记录

本文记录开发阶段的 Host 与模拟镜像证据。独立 reviewer、净树 QA 和最终离线产品镜像结果待回填，当前不能据此宣布放行。现板仍为 `94244d19`，Wave 2 未上板，亦未进行物理断电测试。Wave 1 证据见 [验收记录](S31_wave1.md)。

## 3 MiB 镜像、事务与迁移

2026-12-19 的 `.ci/wave2-mount-profile/report.json` 和 `.ci/wave2-mount-profile/stdout.log` 来自 [mount 测试脚本](../../../tests/s31_wave2/mount/run.py)。Host 链接 ESP-IDF 6.1.1 的 wear levelling、BDL、FatFs、diskio 和项目存储代码，底层 NOR、RTOS 及旧 NVS 由测试夹具模拟。报告为本地阶段产物，版本和文件可能被后续运行覆盖。

| 验证 | 结果与边界 |
| --- | --- |
| 几何与异常 | 3,145,728 B 模拟分区。19 类异常均零擦除、零写入，镜像前后 SHA-256 一致；另有 4 个控制场景。逻辑读取单次注入返回 `storage_io_failed`，损坏 BPB 返回 `storage_mount_failed`。 |
| 六次事务启动 | 六个独立进程依次执行工厂初始化、迁移与编辑、备份改名后注入 DATA_IO、恢复、删除和最终检查。J0/J1 固定为不同簇 27/28，序号为 `0/0 → 3/3 → 4/3 → 4/4 → 5/5 → 5/5`，各次 fsync 为 `0/9/2/1/3/0`。故障后暂时只读，重新挂载恢复 4133 B 脚本，墓碑阻止 create-only 重建。首尾阶段零写入、零擦除。 |
| 旧档案迁移 | 真实 QRP1 解码和 QRP2 JSON 代码处理 2364 B 模拟旧档案，得到 427 B JSON，修订号 `4294967295`、活动人物 3。首次迁移仅一次只读模拟 NVS，后续进程禁止访问 NVS，并逐字段和逐字节核对 DATA 结果。测试见 [profile_case.c](../../../tests/s31_wave2/mount/profile_case.c) 与 [txn_cases.h](../../../tests/s31_wave2/mount/txn_cases.h)。 |
| 同步开销 | 每条路径各 32 次。空同步旧路径擦除 0 次、BDL 32 次。4 KiB 覆写并同步时旧路径 68 次、BDL 96 次，擦除次数增加 41.18%，编程字节分别为 278656 和 394240。这是模拟工作负载统计，不能推断实板磨损或时延。 |
| 工厂镜像 | SHA-256 为 `48360269a6e5a23006c0b520c45a37437e7e0de1f233427a13e7352bdf42cd98`。21 个文件含 18 个脚本和技能文件、两个 4 KiB 日志及种子标记，未预置 QRP1 迁移标记。该镜像仅对应首装，现板升级清单排除 DATA。 |

进程返回与重新挂载验证了上述模拟故障路径，不构成真实闪存物理断电或寿命验证。

## 引擎与控制开发阶段证据

`.ci/wave2-dev3-logs/test_engine.log` 记录 172/172 PASS，`test_engine_no_twdt.log` 记录启动故障 5/5 PASS。Host 使用 IDF 6.1.1 的 C 版 multi_heap 和 TLSF。64 位 Host 对每个 64 KiB 区附加 40 B 并按 8 B 对齐以适配指针宽度，设备使用 ROM TLSF，逻辑 VM 限额保持不变。

[引擎测试](../../../tests/s31_wave2/engine/test_engine.c) 的 12 KiB 正常入口及四个库编译通过，记录峰值 7008 B、64 µs。病态赋值串触发 `compile_memory`，模拟读入阻塞触发 `compile_timeout`。四路调度切片范围为 20–22。四路、语音、编译及输出同时活动时，Host API 到静止为 61833 µs；编译取消为 46947 µs，取消中的半轮未喂狗。这些为 Host 单次观测，不能代表实板时间。测试也覆盖忙循环与 pcall 内撤销、TWDT 订阅及喂狗故障，真实设备调度和安全输出仍待后续验证。

开发阶段存储测试为 618/618，runtime 为 750/750。runtime 使用真实控制协议、运行时、档案及 Lua 引擎，DATA、NVS 和灯为受控模拟，USB 经 CLI 钩子注入。最终版本的独立 QA 汇总待确认。

## 本机复现

准备 ESP-IDF 6.1.1 Python 环境及原生 GCC/G++。脚本会重建其测试输出目录，需保留既有证据时应先移存。

```powershell
& 'C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe' -B tests/s31_wave2/mount/run.py
```

## 待回填与未验证

- 独立 reviewer 的范围、结论和遗留项，独立 QA 的提交、统一 CI 命令、净树状态、报告及测试计数。
- 固定配置离线产品镜像大小、OTA 槽占比、相对基线增量、DIRAM、SHA-256 和告警。原完整架构 `compat` 的结果单列。
- 按波次安排的实板数据保护、真实断电恢复、存储时延与写放大、栈水位和内存峰值、语音与外设终止。本波无上述实板证据，USB 独立接收通道及产品时序留待 Wave 3。
