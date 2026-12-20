# S31 Wave 3 离线验证记录

2026-12-20（UTC+8）｜基准 `e182dd4a`。Wave 3 已完成研发离线验收，待 PM 核验；不代表实板验收或发布。代码净树 `7ac43177b2a11b5bd417ea5db8fd17335b3b85ad`，分支 `feat/s31-unified-engine`，独立 reviewer 终审 GO，P0/P1/P2 和范围外问题均为 0。Wave 2 已由 PM 正式验收，验收提交 `e182dd4a`；历史证据见 [Wave 2 验证](S31_wave2.md)。上次实板恢复记录为 `94244d19`，本波未触板。

## 净树 QA 与构建

此前独立 QA 在上述代码净树执行 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`，92/92 步 PASS，增量构建耗时 111.891 秒。前序 26 套 Host 共 124901 项，新增 11 套共 12215 项，合计 137116 项；包括语音 866/866 和端到端 913/913。结果见 `.ci/wave3-7ac43177-fast.json`。净树 fast 0 Error / 0 Warning；此前开发构建的 10 条弃用提示和 3 条 BT choice NOTE 属于 IDF Kconfig 提示，本次净树 fast 无新增。本次未重跑独立前端套件。

2026-12-20，独立 QA 在只涉及三份档案的 `9615831ae55d47abadf707b7721b8dec1fb29ad7` 净树，从空 `.ci/build-rt` 运行统一 fast，含 reconfigure、Ninja 进度 `[1490/1493] Linking CXX executable edge_agent.elf` 及 bin 生成，93/93 步 PASS、279.266 秒；Host 37 组共 137116 项，E2E 913/913，其报告与此前代码净树 E2E 报告一致。证据 `.ci/wave3-9615831a-fast.json`、`.ci/wave3-9615831a-e2e/report.json`。本次复编专用版大小 3983248 B、静态 DIRAM 120932 B，应用 SHA-256 `f5e9cfe19c97afd5f832e206a54d0703d10ebeba131adddaee71a1f16b067131`；这些是离线复编证据。

独立只读字节比对显示，两份 3983248 B 镜像仅 69 字节不同：4 字节为同日编译时间（11:51:48 → 12:08:43）、32 字节为 app_elf_sha256、1 字节为镜像校验、32 字节为尾部镜像摘要，其余 3983179 字节一致；旧增量实例位于 `.ci/wave3-7ac43177-incremental-build-rt/`，本次复编位于 `.ci/build-rt/`。

源码编译 0 Error / 0 Warning；另有工程既有补丁跳过 1 条、IDF 私有目录 5 条、BT choice NOTE 9 条（6 + 3），以及未计入 warnings 的 Kconfig 弃用提示 24 条。兼容版提示另计。

产品使用 ESP-IDF 6.1.1 编译。仅 `CONFIG_QWEN_REALTIME_ONLY=y` 专用版链接控制面和技能目录，UART0 输出原始日志，原生 USB Serial/JTAG 独占控制面；Qwen 音频资源保持独占。专用版 `edge_agent.bin` 3983248 / 5242880 B（75.97%，较 Wave 2 增加 28144 B，距离 81% 硬门余 263484 B），静态 DIRAM 120932 B（较 Wave 2 增加 2954 B，限额 136336 B，余 15404 B；非动态峰值）。此前 `7ac43177` 增量构建实例 SHA-256 `5a564838c174b4f9f1582f68e2dcfe98f3af7f832a67148b17111d85e3a49e34`。

兼容版同一代码净树 `-Mode compat` 19/19 PASS、113.453 秒，镜像 5238528 / 5242880 B（99.92%，余 4352 B），SHA-256 `c71279a5dd17d5f01f497652de4ff52c498b5a9f6a917140b350d0e31b817150`；见 `.ci/wave3-7ac43177-compat.json` 与 `.ci/wave3-7ac43177-compat-logs/`。full 配置未链接专用 USB 安装和读写符号、`control_plane`、`skill_registry` 及 DATA catalog。

自有源码编译诊断 0 Error / 0 Warning；另有 6 条 CMake 警告（5 条 IDF 私有目录、1 条既有工程 USB 补丁目标头缺失而跳过）、6 条 BT Kconfig choice NOTE 和 1 条容量警告，不可称全环境零警告。

新语音撤回用例初次误期望返回 `QR_IGNORE`，已修正用例并补充撤权后置断言，产品行为未改。匹配 speech_id 的语音撤回事件返回 `QR_SPEECH_END` 结束计时并撤销授权；测试也检查迟到 committed 及后续响应不借权，见 [测试源码](../../../tests/s31_wave3/voice/test_voice.c#L330)。

## 主机端到端与持久化

端到端使用 Host SDK、模拟 USB 字节流及真实 ESP-IDF 6.1.1 FatFs/WL/BDL 链，底层为 3 MiB 模拟 NOR，支持跨进程持久化；结果 `.ci/wave3-7ac43177-e2e/report.json` 为 913/913 PASS，其 SHA-256 `2a8a0e6ae607fff1a384b8ad1f2e21152d219ec95f6dcbbd6fc7e456bfe9f1bc`。独立 store3 为 563/563。入口见 [run.py](../../../tests/s31_wave3/e2e/run.py#L18)，场景见 [scenarios.py](../../../tests/s31_wave3/e2e/scenarios.py#L12)，故障场景见 [faults.py](../../../tests/s31_wave3/e2e/faults.py#L20)。

| 验证项 | 结果 |
| --- | --- |
| 目录与事务 | 20 轮 12288 B 脚本及配对清单双 CRC 逐次回读匹配，两者同代版本 2–21；三次启动技能数 6 / 7 / 5，删除撤销旧快照调用，墓碑阻止重启复活。末次重启的擦除、写入、编程字节、同步均为 0。 |
| 中断与恢复 | 三次 ACK 丢失；上传及编译期间 STOP，覆盖重连核对与旧上传失效。 |
| 故障启动 | `faults[]` 空白介质使用 6 个只读固件技能；已挂载卷事务日志损坏时技能数为 0，不回退旧技能。两种情形提交和删除拒绝，擦除、写入、编程字节、同步均为 0，镜像前后哈希一致。 |

工厂模拟镜像 SHA-256 `48360269a6e5a23006c0b520c45a37437e7e0de1f233427a13e7352bdf42cd98`；最终模拟镜像 SHA-256 `316354a0f0599ed7041ad3f2b4c3cd5318802208cf318dbdb81e4a782b8f7328`，均为 3145728 B。哈希对应 Host 模拟介质，不是现场板镜像。

Host 场景覆盖 `demo_calc`：旧唤醒快照返回 42，更新后下次唤醒返回 43，删除后立即撤权；大小写别名写入被拒。脚本上限 12288 B，清单上限 1024 B，脚本与依赖库合计上限 12288 B；编译限制 96 KiB 和 25 ms，非实板实时性保证。清单仅允许显式声明的库，提交时只编译校验；脚本与同名清单支持配对事务。唤醒持有不可变快照。无卷才可回退只读固件副本；恢复失败不回退，首次空基线事务撕裂时拒写。详情见 [技能指南](../../02_specs/S31_Lua_skills.md) 与 [控制协议](../../02_specs/S31_control_protocol.md)。

## 验收边界

上述证据为离线构建与 Host 模拟，不能证明真实 USB 物理往返、真实急停和外设停止、实板声学、动态内存或栈水位、真实 Flash 断电及写放大。物理验证待 Wave 5；Wave 4 是否启动待 PM 决定。未烧录、未发布；首装 DATA 与在用板升级清单不得混用。