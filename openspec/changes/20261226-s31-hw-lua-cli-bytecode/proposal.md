# Proposal: ESP32-S31 CoreBoard-1 全引脚 Arduino/RPi 风格 Lua 硬件引擎 + 独立 `luac` 字节码分区 + 5 通道统一 CLI 与消息队列

- **Change ID**: `20261226-s31-hw-lua-cli-bytecode`
- **Status**: Confirmed by Boss (2026-12-26)
- **Target Branch**: `feat/s31-voice-ux-sprint-a`

## 1. 背景与目标
将 ESP32-S31-Function-CoreBoard-1 打造为真正可编程的嵌入式 AIoT 运行平台：
1. **侧边 J2 全引脚 Arduino/RPi 风格 Lua 封装**：将 CoreBoard-1 侧边 J2 引出的 25 根可用引脚（`GPIO 0..4, 20..25, 35..40, 42..49`；`GPIO61` BOOT 只读）及其支持的芯片硬件外设能力全量封装给 Lua，支持脚本动态初始化/使用以及反初始化（`deinit`）恢复默认高阻态；引脚功能全由 Lua 自行配置，统一 `pin_mgr` 管理归属、防冲突与退出回收。
2. **源码根目录/`Library/` + 独立 Flash 分区字节码（`luac`）**：源码区统一为根目录主脚本（`/<name>.lua`）+ `/Library/<name>.lua` 库目录；主脚本与库统一通过 Lua 解析器（`lua_load` + `lua_dump`）预编译为二进制字节码，另存到独立 Flash 物理分区 `luac`（`0xFAA000`, `320K`，零移动既有分区）；运行与 `require()` 直接从字节码区加载。带 `--[[@skill]]` 头的根目录主脚本继续自动暴露给 Sophia 语音 AI，`Library/` 永不暴露给 AI。
3. **5 通道统一 CLI + 双路由 + Lua 消息队列**：UART0、USB、网口（RJ45 千兆以太网 YT8531 + 局域网 TCP/WebSocket）、本地 Web 终端、远端服务器（可配置 `ws://`/`wss://` 长连）全部接入统一 CLI 路由器，支持分片/单行上传脚本与库、编译字节码、管理运行态与下发指令；指令按前缀格式区分给 C 执行或压入消息队列由 Lua 脚本主动读取并回传来源通道。

## 2. 明确不做（Non-Goals）
- **不破坏现有音频/系统硬红线**：I2C0 (`50,51`)、I2S0 (`52..56`)、ES8311、PA (`57`)、板载 RGB (`60`)、UART0 (`58,59`)、Flash/PSRAM/USB 及 EMAC RGMII (`5..19`) 永不开放给 Lua `pin_mgr`。
- **不移动任何既有分区偏移**：新增 `luac` 分区利用 `partitions_16MB.csv` 尾部空闲区域（`0xFAA000`, `320K`），`nvs`/`otadata`/`ota_0`/`ota_1`/`system`/`storage` 地址完全不变。
- **不保留旧 `scripts/` 与 `lib/` 双轨路径**：删旧留新，一次性迁移全部内置单文件技能至根目录 `/<name>.lua` 与 `/Library/`。
- **不在未经老板明确授权下触碰 COM4、刷写或擦除实板、合并主干或推送远端**。

## 3. 验收标准
1. 独立 `luac` 分区表（`partitions_16MB.csv`）生成通过，所有既有分区偏移保持不变；主脚本与 `Library/` 上传/开机同步均自动编译为 Lua 5.4 字节码写入 `luac` 分区，运行与 `require()` 均从字节码区直接加载执行。
2. `pin_mgr` 与全部 Arduino/RPi 风格硬件外设模块（`pin`, `gpio`, `pwm`, `adc`, `i2c`, `spi`, `uart`, `rmt`, `pcnt`, `can`）编译零警告零错误，全部具备 `setup` + `deinit` 恢复默认态能力，硬锁引脚编译期与运行期双拒绝。
3. 5 路 CLI（UART0、USB、RJ45/Wi-Fi TCP `2323` & WS `/ws/cli`、本地 Web HTTPS、远端服务器 WS 客户端）共用同一套 `claw_cli` 双路由与 `claw_msgq` 消息队列，Lua 侧支持 `cli.recv`/`cli.poll`/`cli.reply` 精准回传原通道。
4. S31 Web 控制台同步升级：适配根目录主脚本 + `Library/` 目录、展示 `luac` 字节码状态、新增实时 CLI 终端、J2 引脚实时占用图与远端服务器配置；前端 `typecheck` + `build:realtime` 通过且逐字节嵌入固件。
5. 固件全量构建 0 Error / 0 Warn，OTA 占用 <95% 且余量 ≥262 KiB，产出完整交付报告与安全升级（先备份 NVS 再更新分区表+APP）清单。
