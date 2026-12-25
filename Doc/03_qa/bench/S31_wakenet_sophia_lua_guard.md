# S31 方案 C 离线验收记录

2026-12-25（UTC+8）｜分支 `feat/s31-voice-ux-sprint-a`｜基线 `b9740585cb2104effad004ae5cd230bfd28fa884`｜受测提交 `95f86d702f56aeff2b6bb00b11bf2683b4edd27b`。

本记录为离线构建和测试证据，不代表已试烧、实际误唤率或实板连网提速通过。规格及实施记录见 [OpenSpec 任务](../../../openspec/changes/20261225-s31-wakenet-sophia-lua-guard/tasks.md)。

## 净树验证与独立复核

从空构建目录依次运行三轮，起止工作树均干净。使用 ESP-IDF v6.1.1、STM32Cube Node 22.23.1、pnpm 10.34.10。仅对构建进程设置 `IDF_COMPONENT_STORAGE_URL=https://components-file.espressif.cn`、`CCACHE_DISABLE=1` 和 `IDF_CCACHE_ENABLE=0`。两套编译命令均未使用 ccache。

| `scripts/ci.ps1 -Mode` | 通过 | 失败 / 跳过 | 报告耗时 | 证据 |
| --- | ---: | ---: | ---: | --- |
| full | 128/128 | 0 / 0 | 381.875 s | `.ci/sophia-95f86d70-full.json` |
| compat | 19/19 | 0 / 0 | 291.750 s | `.ci/sophia-95f86d70-compat.json` |
| frontend | 12/12 | 0 / 0 | 23.156 s | `.ci/sophia-95f86d70-frontend.json` |

三轮报告耗时合计 696.781 s，含切换的墙钟为 699.274 s。Host 49 组、252,721 项，其中 Wave 4 子集 12 组、115,605 项，含 voice 3,318、audio 104,666、Wi-Fi 23、integration 522。Python 11 项通过。前端通用 790/790、专用 55/55，类型检查、两版构建和 `verify_embedded_models` 均通过。

自有源码 0 Err / 0 Warn。三轮 CI 各有 27、20、2 条告警，已按 Kconfig、IDF include、CMake、Node VM、兼容分区接近满及专用版 80% 容量提醒归类。jsdom 未实现 Canvas 的 `getContext`，本次没有验证实机动效。

独立只读复核 `b9740585..95f86d70` 结论 **GO**，无阻断项，无 Out-of-Spec 越界。保留两项非阻塞风险。

- `audio/qr_wake.c:99` 的阈值接口若持续失败，固件每秒重试。双声确认仍有效，实际阈值可能未切换。
- `net/qr_wifi_ps.h:49` 的省电恢复若持续失败，固件释放引用、重试一次后告警。实际待机功耗须实板确认。

## 资源与功能证据

资源对照采用上一次净树候选 `f21fdd051583a65eb0ebb88fab9cd77f256487d8`。

| 指标 | 方案 C 专用版 | 变化 | 兼容版 | 变化 |
| --- | ---: | ---: | ---: | ---: |
| APP | 4,931,504 B | +890,096 B | 5,238,480 B | 0 B |
| OTA 占用 | 94.060974% | +16.977234 个百分点 | 99.916077% | 0 |
| OTA 余量 | 311,376 B | −890,096 B | 4,400 B | 0 B |
| 静态 DIRAM | 126,776 B | +5,564 B | 183,500 B | 0 B |
| 静态 PSRAM | 23,712 B | 0 B | 0 B | 0 B |
| 网页 gzip | 81,791 B | −48 B | 135,745 B | 0 B |

专用版距 95% 上限还有 49,232 B。按 262 KiB 最低余量计算，实际可再增长 43,088 B。兼容版距 4,352 B 下限只多 48 B。

兼容 APP 的长度、OTA 余量和静态内存与前版相同，整包 SHA-256 不同。按 ELF `.flash.text` 中 11,564 个不同函数名对照，`qr_session_receive` 由 3,366 B 变为 3,362 B，432 个函数地址前移 4 B。兼容构建未启用 Wave 4 守护路径。两次 APP 内的通用网页 gzip、MN7 四词包、原“大小姐”单喊 PCM 和打断音包均逐字节一致。见 `.ci/sophia-95f86d70-compat-compare.json`。

本次 `frontend_source/` 目录树与 PM 基线 `b9740585` 完全一致，各自网页在对应 APP 内仅出现一次。

| 嵌入网页 | SHA-256 |
| --- | --- |
| 专用 | `84f69f621734dc18b0e23263293d22cb973a8818e1d672834285de6dea18f640` |
| 通用 | `6a59047e4040c658b07bf1a9b6ead62a9335cac510e8aa6f8d007025de18816b` |

### 行为与容量核查

- 专用双模型 `wn10_sophia` 和 `mn7_cn` 解压合计 3,477,620 B，低于 4 MiB 上限。WakeNet 以单声道 PSRAM 模式 `DET_MODE_95` 运行，按采样块长度适配待机输入。MN7 仅用于播报期的 `deng yi xia`、`zan ting`、`ting yi xia`。保留待机电平、命中、阈值和守护状态日志。
- 专用 Sophia 单喊由本机 Windows System.Speech 的 Microsoft Zira Desktop 单次离线合成。裁剪后为 16 kHz 单声道 PCM16，10,240 采样、640 ms、20,480 B，峰值范围 −16,397 至 16,920，无饱和。SHA-256 为 `744175b7acfc2e6c92dcf8034f9d22ac1cb7a4923e09ec482f291a37712194c9`。
- 守护仅存于 RAM，未授权脚本返回 `wake_guard_denied`。观影、通话、误唤及手动语音指令的默认时长分别为 120、30、45、60 分钟，显式时长优先，C 层限制为 5–480 分钟。严格模式提高阈值，首声仅请求短灯效，不连云端。间隔小于 500 ms 忽略，500–6,000 ms 含端点放行，超窗重新计首声。会话结束仍保留有效期，恢复指令或到期重置阈值。
- 连接、重连及预取共用 Wi-Fi 性能引用。首个引用请求 `WIFI_PS_NONE`，最后一个退出请求 `WIFI_PS_MIN_MODEM`。已覆盖异常、取消、超时和 Wi-Fi 未就绪路径。未改 NVS V2，`qr_config_t` 保持 2,041 B。8 个内置技能、5 个用户槽与 5 个系统工具的满载工具 JSON 为 6,421/8,192 B，`session.update` 为 14,852/24,576 B。
- 已计入的语音动态 PSRAM 分配估算为待机 4,549,916 B、会话 5,481,920 B，均较历史候选增加 807,957 B。此数未覆盖静态区、推理库内部开销、网络及分配器，实板须测剩余堆和峰值。
- 专用构建对 63 个 ESP-DL C++ 单元使用 `-Oz`，在构建目录内拆分汇编对象并保留四个所需内核，未改供应商源码。已独立对比指令字节和对齐，核对 5,166 个内部目标和 192 对循环。升级 ESP-SR 后需重新核对对象、入口和指令。

## 离线产物与升级边界

| 产物 | 路径 | SHA-256 |
| --- | --- | --- |
| 专用 APP | `.ci/build-rt/edge_agent.bin` | `67202957196b4275d8b0ba65fa114cf0829c32239bb54f2ec569cadfe806f67a` |
| 兼容 APP | `.ci/build-compat/edge_agent.bin` | `29e6288f1f51e4371bc9d5250bab3f0cb46da75fb935e9d930b828f1bb2fb81e` |
| 离线 ZIP（4,228,319 B） | `.ci/packages/esp-claw-esp32s31-95f86d702f-1798173527726086100.zip` | `1c099c29702546d698ee0a3772e8ae04150806dc862c3e2a0c78fb2934d73032` |

ZIP 的 10 项内容及清单已核验。新板首装使用 `0x2000` bootloader（SHA-256 `d056d79394d7db6505f3406d9ad1d9ca5a88f71e89a24ae3696df3b8d3344f8d`）、`0x9000` partition table（`46a6c00b7e1e00a9880e2c0dc458da5f1c33fe62d13ae838dfb8f944fa431024`）、`0x10000` 初始 OTA 数据（`7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f`）、`0x20000` 专用 APP（与上表同哈希）。在用板升级只使用 `edge_agent.bin`，不得套用首装清单。

若经另行授权并现场确认 `ota_1` 起址为 `0x520000`，按本次 APP 长度计算的末字节为 `0x9d3faf`，末扇区 APP 之外 `0x9d3fb0..0x9d3fff` 共 80 B 须保全。未连接设备核实当前板况。

## 另获授权后的实板清单

- 先核对芯片、分区、活动槽和 OTA 数据，确认可靠备份，制定隔离写入和回读清单。
- 启动后核对双模型、实际帧长、阈值、待机电平、音频时钟、PSRAM 余量和持续运行稳定性。
- 对比安静与电视背景下真人单喊、双喊的漏唤率和误唤率。核验首声灯效、三打断词、语义守护、自然退场及到期恢复。
- 对比 WSS 建连、重连及预取耗时。检查失败退出后待机功耗和省电恢复。

复核记录保存在 `.ci/sophia-95f86d70-audit.json`、`.ci/sophia-95f86d70-SHA256SUMS.txt`、`.ci/sophia-95f86d70-review.json` 和 `.ci/sophia-c/wake-asset.json`。日志、size 和 ccache 记录留于本机 `.ci/`。
