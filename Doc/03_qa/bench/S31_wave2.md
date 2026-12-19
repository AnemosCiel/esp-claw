# S31 Wave 2 验证记录

Wave 2 离线研发内验完成，待 PM 核验放行 Wave 3。代码基线 `cf678d69`，主实现 `aa3e08d3`，修复后代码提交 `7ef381a39587f11bee86a7d7b2d18e9fc08f9c6b`。独立 reviewer 复核 GO，未发现 P0/P1/P2 或范围外问题。最终跨供应商双异构审计尚未进行。按 Wave 1 恢复证据现板为 `94244d19`，Wave 2 未上板，亦未进行物理断电测试。Wave 1 证据见 [验收记录](S31_wave1.md)。

## 独立验收与资源

独立 QA 在 `feat/s31-unified-engine` 的 `7ef381a3` 净树运行 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`，68/68 步 PASS，107.578 秒，26 组 Host 共 123974 项。完整报告 `.ci/wave2-7ef381a3-fast.json`，归档日志 `.ci/wave2-7ef381a3-logs/`。同一净树的 `-Mode frontend` 12/12 步 PASS，包含 typecheck、通用版 777/777 和专用版 844/844，报告 `.ci/wave2-7ef381a3-frontend.json` 与 `.ci/wave2-7ef381a3-frontend-logs/`。`.ci/last-report.json` 会被后续运行覆盖。

| 配置 | 离线构建结果 |
| --- | --- |
| 专用版 | `edge_agent.bin` 3955104 / 5242880 B，占 OTA 75.44%，相对 Wave 1 基线 3927952 B 增加 27152 B。SHA-256 `c3d9028b36edfb6f7db7a440a7724643dc56b80437eb2b91fd5773c9666db90a`。80% 为警戒，81% 为硬门，均未达到。 |
| 静态 DIRAM | 117978 B，相对 Wave 1 参考 111760 B 增加 6218 B，低于 136336 B 上限。静态值不代表动态峰值。 |
| 原完整架构 `compat` | 同源码工作树复建 `-Mode compat` 19/19 PASS，253.250 秒；5238544 / 5242880 B，占 OTA 99.92%，仅余 4336 B，容量接近耗尽。报告 `.ci/wave2-fix-compat.json`，当次工作树为 dirty，不能称为净树构建。 |

自有代码编译器 0 Error / 0 Warning。`idf_build` 原始输出另有 12 条环境提示，包含 6 条蓝牙 NOTE、5 条私有头目录提示、1 条旧 USB 补丁跳过。不能将其表述为全环境零告警。两套前端测试的警告计数也见对应报告。

审查发现的四处问题已闭环，分别是单轮撤权与 RMT 输出竞态、旧网页 128 字节和高位 revision 兼容、删除档案后的显式重建，以及 QRP2 `active` 浮点舍入。灯光在发送中撤权后最多补发两次黑帧，失败保留安全重试状态。驱动持续故障可能仍无法熄灯，尚无实板测量。

## 3 MiB 镜像、事务与迁移

净树 QA 的 `.ci/wave2-7ef381a3-logs/test_wave2_mount.log` 与报告来自 [mount 测试脚本](../../../tests/s31_wave2/mount/run.py)。Host 链接 ESP-IDF 6.1.1 的 wear levelling、BDL、FatFs、diskio 和项目存储代码，底层 NOR、RTOS 及旧 NVS 由测试夹具模拟。

跨进程哈希复查材料另存于 `.ci/wave2-7ef381a3-mount/`，含 `report.json`、三份镜像和两份档案快照，六个文件均与 CI 原报告的产物记录一致。

| 验证 | 结果与边界 |
| --- | --- |
| 几何与异常 | 3,145,728 B 模拟分区。19 类异常均零擦除、零写入，镜像前后 SHA-256 一致；另有 4 个控制场景。逻辑读取单次注入返回 `storage_io_failed`，损坏 BPB 返回 `storage_mount_failed`。 |
| 六次事务启动 | 六个独立进程依次执行工厂初始化、迁移与编辑、备份改名后注入 DATA_IO、恢复、删除和最终检查。J0/J1 固定为不同簇 27/28，序号为 `0/0 → 3/3 → 4/3 → 4/4 → 5/5 → 5/5`，各次 fsync 为 `0/9/2/1/3/0`。故障后暂时只读，重新挂载恢复 4133 B 脚本，墓碑阻止 create-only 重建。首尾阶段零写入、零擦除。 |
| 三次档案启动 | 删除后重启为空访客 revision 0，显式保存重建为 revision 1，再次重启逐字段和逐字节核对。三次均零 NVS 读取，J0/J1 序号 `6/6 → 7/7 → 7/7`，fsync `3/3/0`，末次零写入、零擦除。自动迁移仍受墓碑约束。 |
| 旧档案迁移 | 真实 QRP1 解码和 QRP2 JSON 代码处理 2364 B 模拟旧档案，得到 427 B JSON，修订号 `4294967295`、活动人物 3。首次迁移仅一次只读模拟 NVS，后续进程禁止访问 NVS，并逐字段和逐字节核对 DATA 结果。测试见 [profile_case.c](../../../tests/s31_wave2/mount/profile_case.c) 与 [txn_cases.h](../../../tests/s31_wave2/mount/txn_cases.h)。 |
| 同步开销 | 每条路径各 32 次。空同步旧路径擦除 0 次、BDL 32 次。4 KiB 覆写并同步时旧路径 68 次、BDL 96 次，擦除次数增加 41.18%，编程字节分别为 278656 和 394240。这是模拟工作负载统计，不能推断实板磨损或时延。 |
| 工厂镜像 | SHA-256 为 `48360269a6e5a23006c0b520c45a37437e7e0de1f233427a13e7352bdf42cd98`。21 个文件含 18 个脚本和技能文件、两个 4 KiB 日志及种子标记，未预置 QRP1 迁移标记。该镜像仅对应首装，现板升级清单排除 DATA。 |

进程返回与重新挂载验证了上述模拟故障路径，不构成真实闪存物理断电或寿命验证。

另有 [store 故障注入测试](../../../tests/s31_wave2/store/test_store.c) 中的 `cut_tests` 覆盖数据分块、PREPARE 撕裂及同步、备份与发布改名、COMMIT 撕裂及同步、清理、恢复中再次中断和盘满。这是 Host 故障注入，与上述九个独立进程使用真实 IDF 文件系统链、模拟底层设备的验证分别记录，均不代表硬件断电。净树报告的升级清单仅包含 `edge_agent.bin`。

## 引擎与控制净树证据

`.ci/wave2-7ef381a3-logs/test_engine.log` 记录 172/172 PASS，`test_engine_no_twdt.log` 记录启动故障 5/5 PASS。Host 使用 IDF 6.1.1 的 C 版 multi_heap 和 TLSF。64 位 Host 对每个 64 KiB 区附加 40 B 并按 8 B 对齐以适配指针宽度，设备使用 ROM TLSF，逻辑 VM 限额保持不变。

净树报告的 `runtime.lua_abi` 检查 71 个编译单元，覆盖 Lua 源码、引擎和 Lua 使用方的 `LUA_32BITS=1`，并检查 Lua 源码的 `LUAI_MAXCCALLS=32`，缺失和无效项均为空。引擎日志记录后台池含元数据预留 267312 / 294912 B，29 次整区回收并合并。

[引擎测试](../../../tests/s31_wave2/engine/test_engine.c) 的 12 KiB 正常入口及四个库编译通过，记录峰值 7008 B、58 µs。病态赋值串触发 `compile_memory`，模拟读入阻塞触发 `compile_timeout`。四路调度切片范围为 20–21。四路、语音、编译及输出同时活动时，Host API 到静止为 47055 µs；编译取消为 31462 µs，取消中的半轮未喂狗。这些为 Host 单次观测，不能代表实板时间。测试也覆盖忙循环与 pcall 内撤销、TWDT 订阅及喂狗故障，真实设备调度和安全输出仍待后续验证。

净树存储测试为 618/618，runtime 为 750/750，voice 为 645/645，挂载 32 项。runtime 使用真实控制协议、运行时、档案及 Lua 引擎，DATA、NVS 和灯为受控模拟，USB 经 CLI 钩子注入。任务栈的配置、核和优先级见 [Wave 2 规格](../../02_specs/S31_wave2.md)，不能视为运行时栈水位。

## 本机复现

准备 ESP-IDF 6.1.1 Python 环境及原生 GCC/G++。脚本会重建其测试输出目录，需保留既有证据时应先移存。

```powershell
& 'C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe' -B tests/s31_wave2/mount/run.py
```

## 未验证

- 按波次安排的实板数据保护、真实断电恢复、存储时延与写放大、栈水位和内存峰值、语音与外设终止。本波无上述实板证据，USB 独立接收通道及产品时序留待 Wave 3。
- PM 对本波的核验，以及最终跨供应商双异构审计尚待完成。
