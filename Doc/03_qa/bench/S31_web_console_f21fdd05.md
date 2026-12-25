# S31 三控制台 Web 离线验收

2026-12-25（UTC+8）｜分支 `feat/s31-voice-ux-sprint-a`｜受测提交 `f21fdd051583a65eb0ebb88fab9cd77f256487d8`。本次为离线验收，未操作实板。试烧须等待老板另行授权。此前 `c90f9273` 现场首窗未捕获待机电平，HTTPS 及自然道别、天气实测仍待核，见 [Sprint A2 现场记录](S31_voice_ux_sprint_a2.md)。

## 修复与审查

上轮 `a00ab247` 的 `verify_embedded_models` 因专用网页解压后包含 `Serena` 而失败，报告留在 `.ci/web-s31-a00ab247-full.json`。PM 的 `f21fdd05` 更正六处音色卡片副标题并增加三项静态断言。独立 reviewer 对 `a00ab247..f21fdd05` 给出 GO，P0/P1 为零，Out-of-Spec 核查无越界。该区间仅涉及专用网页 gzip、`RhodesVoiceCards.tsx` 和 `test/realtime.cjs`，没有 C、CI、音频或保护区改动。此前 `cb657fe8..a00ab247` 的前端变更范围已独立复核。

非阻断 P2 是静态断言逐名检查 `Serena` 和 `xuxiaoqiao_v3.1`，未逐名列出 `Cherry` 和 `Chelsie`。本候选专用网页扫描未发现这些旧名称，模型引用为 `qwen3.8-omni-flash-realtime`。

## 净树测试

三次依次运行 `scripts/ci.ps1` 的 `full`、`compat`、`frontend` 模式，受测提交及执行前后工作树均一致且干净。固件构建从空目录开始，`CCACHE_DISABLE=1`、`IDF_CCACHE_ENABLE=0`，CMake 缓存关闭 ccache 且编译命令中无 ccache。进程级设置 `IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn`，Node 为 STM32Cube 22.23.1，pnpm 10.34.10，ESP-IDF v6.1.1。

| 模式 | 结果 | 耗时 | 退出码 | 报告 |
| --- | --- | --- | --- | --- |
| full | 126/126，零失败、零跳过 | 371.828 s | 0 | `.ci/web-s31-f21fdd05-full.json` |
| compat | 19/19，零失败、零跳过 | 312.265 s | 0 | `.ci/web-s31-f21fdd05-compat.json` |
| frontend | 12/12，零失败、零跳过 | 23.563 s | 0 | `.ci/web-s31-f21fdd05-frontend.json` |

full 包含 48 组 Host 共 251,794 项检查，Python 11 项，网页测试通用版 790/790、专用版 53/53，类型检查通过。`verify_embedded_models`、网页及唤醒资源嵌入检查通过。自有源码编译为 0 Err / 0 Warn。三模式日志中工具和配置提示分别为 26、20、2 条，包含 Kconfig、SDK、Node VM 和项目 CMake 补丁提示，兼容版还报告分区接近满载。各模式对应 `-logs/`、`-time.json`、`-console.log`，固件模式另有 `-size.json`、`-ccache.json`，均以 `.ci/web-s31-f21fdd05-` 为前缀。综合核对记录为 `.ci/web-s31-f21fdd05-audit.json`。

jsdom 不支持 Canvas 实绘，测试不能证明浏览器动效像素或实板 HTTPS 行为。专用网页无 hash 时默认 `#wifi`，另有 `#tasks`、`#voice`、`#persona`，包中 README 的旧 `#qwen` 入口兼容到 `#voice`。

## 资源与内嵌核对

以下变化均相对 `c90f9273` 的同模式构建。OTA 分区均为 5,242,880 B。

| 指标 | 专用版 | 变化 | 兼容版 | 变化 |
| --- | ---: | ---: | ---: | ---: |
| APP | 4,041,408 B | +14,912 B | 5,238,480 B | -16 B |
| OTA 占用 | 77.083740% | +0.284424 pp | 99.916077% | -0.000305 pp |
| 槽内余量 | 1,201,472 B | -14,912 B | 4,400 B | +16 B |
| 静态 DIRAM | 121,212 B | 0 B | 183,500 B | 0 B |
| 静态 PSRAM | 23,712 B | 0 B | 0 B | 0 B |
| 网页 gzip | 81,839 B | +14,911 B | 135,745 B | -16 B |

专用版低于 81% 上限，按字节计算距上限 205,324 B。兼容版高于 4,352 B 红线 48 B。通用网页相对基线的 -16 B 源于 Tailwind CSS 变化，删除 `grid-cols-[auto_1fr]`，并将 `.ring` 合入 `.ring-1` 规则，JavaScript 和其余 HTML 字节相同。

专用 gzip 在 APP 的 `0x2ab28` 唯一匹配，与 ELF `.flash.rodata` 字节一致。兼容 gzip 在 APP 的 `0x5a3b4` 唯一匹配，也与 ELF 对应段字节一致。两版均未嵌入对方网页。唤醒词资源仍为 `da xiao jie` 与 `deng yi xia`、`zan ting`、`ting yi xia`，资源哈希与基线一致。

## 产物清单

| 产物 | 大小 | SHA-256 |
| --- | ---: | --- |
| `.ci/build-rt/edge_agent.bin` | 4,041,408 B | `06c2d356284a88a4f6e8926ffc8e3e15e3746e4f75fe3c3e424322f69676795a` |
| `.ci/build-compat/edge_agent.bin` | 5,238,480 B | `11d93002dfe02be0e3d58f7825f42b4b502d9a269acc070a332d897fe017cd8c` |
| `application/edge_agent/components/http_server/frontend_source/dist-realtime/index.html.gz` | 81,839 B | `c44a139b2bba5bc6019bb9deae1b89774e1caa1f21c3c755f3548039ac4e590a` |
| `application/edge_agent/components/http_server/frontend_source/dist/index.html.gz` | 135,745 B | `6a59047e4040c658b07bf1a9b6ead62a9335cac510e8aa6f8d007025de18816b` |
| `.ci/packages/esp-claw-esp32s31-f21fdd0515-1798168598434061300.zip` | 3,332,240 B | `c3aeab48113b44a2fa3e90e34ccb1da7ff5281504dfe84141c6b05a18377ee21` |

完整核对清单为 `.ci/web-s31-f21fdd05-SHA256SUMS.txt`。ZIP 的 10 项 CRC、九项清单哈希和文件夹内容一致，包内 APP 与专用构建 APP 一致。

首装清单包含 `bootloader/bootloader.bin`（`0x2000`）、`partition_table/partition-table.bin`（`0x9000`）、`ota_data_initial.bin`（`0x10000`）和 `edge_agent.bin`（`0x20000`）。在用板升级清单 `upgrade_images` 仅包含 `edge_agent.bin`。两种清单不得混用。

仅按离线地址推算，若后续获授权将本 APP 原位写至 `ota_1` 的 `0x520000`，APP 末地址为 `0x8faabf`，末扇区 `0x8faac0..0x8fafff` 的 1,344 B 须保全。此计算不确认现场活动槽，也不构成烧录授权。
