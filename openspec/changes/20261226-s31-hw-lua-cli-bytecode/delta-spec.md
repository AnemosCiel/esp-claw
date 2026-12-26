# Delta Spec: S31 全引脚 Arduino/RPi 风格 Lua API + `luac` 字节码分区 + 5 通道 CLI 与消息队列

## REMOVED Requirements
- 移除旧 `DATA/scripts/<name>.lua` 与 `DATA/lib/<name>.lua` 路径约定，统一迁移至 `DATA` 根目录主脚本与 `DATA/Library/` 库目录。
- 移除仅放行 `GPIO4, GPIO5` 的临时极窄引脚掩码，替换为完整 CoreBoard-1 侧边 J2 25 根引脚白名单 + 动态 `pin_mgr`。

## ADDED Requirements

### 1. 独立 `luac` 字节码 Flash 分区与脚本目录模型
- **分区表 (`application/edge_agent/partitions_16MB.csv`)**：
  - 保留既有分区偏移完全不变：`nvs (0xA000, 24K)`, `otadata (0x10000, 8K)`, `phy_init (0x12000, 4K)`, `ota_0 (0x20000, 5M)`, `ota_1 (0x520000, 5M)`, `system (0xA20000, 2600K)`, `storage (0xCAA000, 3M)`。
  - 尾部追加独立字节码分区：`luac, data, 0x82, 0xFAA000, 320K`（结束于 `0xFFA000` < `16M`）。
- **源码存储布局（`DATA` 根目录）**：
  - 主脚本：`<name>.lua`（位于 `DATA` 根目录；`name` 匹配 `^[a-z][a-z0-9_]{0,31}$`，单文件 ≤12,288 B）。
  - 库脚本：`Library/<name>.lua`（位于 `DATA/Library/`，通过 `require("<name>")` 引用，**永不暴露给语音 AI**）。
  - 根目录主脚本头部含 `--[[@skill {...}]]` 且 `enabled != false` 时自动暴露给 Sophia 语音 AI；不含该头的主脚本作为普通/常驻主脚本运行，可通过 CLI/Web 启动至后台 Fleet Lane 或直接试跑。
- **字节码编译器与独立分区存储 (`luac_store`)**：
  - 上传、保存或开机检测到源码 CRC32 与 `luac` 分区记录不一致时，调用 Lua 解析器 `lua_load` + `lua_dump(L, writer, ctx, strip=0)` 将主脚本或 `Library/` 脚本编译为 Lua 5.4 二进制字节码。
  - 每条字节码记录包含魔数、格式版本、`kind` (`root`/`lib`)、`name`、`src_crc32`、`bc_len`、`bc_crc32` 与字节码净荷，写入 `luac` 物理分区（4 KiB 扇区对齐槽位，支持至少 48 项 × ≤16 KiB 字节码，带 CRC32 校验）。
  - 运行主脚本与 `require("<lib>")` 时**优先直接从 `luac` 物理分区按二进制模式 (`"b"`) 装载字节码**；若在用板尚未刷新分区表（未找到 `luac` 分区），记录明确告警并优雅回退源码装载而不崩溃。

### 2. CoreBoard-1 侧边 J2 全引脚表与统一 `pin_mgr`
- **开放引脚集合（`board_profile.h`）**：
  - 完整开放 J2 侧边引出的 **25 根通用/复用引脚**：
    - `GPIO 0, 1, 2, 3, 4`
    - `GPIO 20, 21, 22, 23, 24, 25`（SDIO 复用）
    - `GPIO 35, 36, 37, 38, 39, 40`
    - `GPIO 42, 43, 44, 45, 46, 47, 48, 49`（8 路 12-bit ADC1）
  - `GPIO 61`（BOOT 按键）允许只读输入（`gpio.setup(61, "in")` / `gpio.read(61)`），禁止输出/复用。
  - **编译期 `_Static_assert` + 运行期双硬锁禁止引脚**：音频 I2C0 (`50,51`)、I2S0 (`52..56`)、PA (`57`)、UART0 (`58,59`)、RGB (`60`)、EMAC RGMII (`5..19`)、Flash/PSRAM/USB 专用脚。
- **统一引脚管理器 (`claw_pin_mgr`)**：
  - 追踪每根引脚的当前归属模块（`NONE/GPIO/PWM/ADC/I2C/SPI/UART/RMT/PCNT/CAN`）、总线/通道 ID 及所属脚本/Lane。
  - 任意外设初始化前须申请引脚所有权；已被占用返回 `"pin_busy"`，非法引脚返回 `"pin_denied"`。
  - 反初始化（`deinit`）或脚本停止/异常退出/Kill-All 时，自动反初始化对应硬件驱动并调用 `gpio_reset_pin()` 恢复默认高阻复位状态，释放引脚供后续 Lua 脚本复用。

### 3. Arduino / 树莓派风格全套硬件 Lua API（通过 `claw_lua_api` 统一注册，Voice 与 Fleet 共享）
新增/统一能力位（`@skill.caps` 声明，非技能主脚本由运行时按配置授予，CLI/Web 默认开放全部硬件能力）：
- **`pin`**（默认开放）：
  - `pin.list()` → 返回所有 J2 可用引脚数组 `[{pin, owner, mode, adc_ch?}]`
  - `pin.deinit(pin)` → 反初始化单个引脚并恢复默认状态
  - `pin.reset_all()` → 释放全部由 Lua 占用的引脚并恢复默认状态
- **`gpio`**（`cap: "gpio"`）：
  - `gpio.setup(pin, mode[, pull])`：`mode` 为 `"in"|"out"|"od"|"in_pullup"|"in_pulldown"`，可选 `pull` `"none"|"up"|"down"`
  - `gpio.read(pin)` → `0 | 1`
  - `gpio.write(pin, level)`
  - `gpio.toggle(pin)`
  - `gpio.attach_irq(pin, edge)`（`"rising"|"falling"|"both"`，边沿触发事件推入引脚事件队列） / `gpio.poll_irq([timeout_ms])` → `{pin, level, ts_ms}` 或 `nil` / `gpio.detach_irq(pin)`
  - `gpio.deinit(pin)` → 解除中断并 `gpio_reset_pin(pin)` 恢复默认状态
- **`pwm`**（`cap: "pwm"`，基于 LEDC，8 通道 / 4 定时器）：
  - `pwm.setup(pin, freq_hz[, duty_pct[, res_bits]])`
  - `pwm.duty(pin, duty_pct)`（0.0..100.0）
  - `pwm.freq(pin, freq_hz)`
  - `pwm.servo(pin, angle_deg)`（Arduino 语法糖：50 Hz，0..180° 映射 500..2500 us）
  - `pwm.deinit(pin)` → 停止通道并复位引脚
- **`adc`**（`cap: "adc"`，ADC1 8 通道 `GPIO 42..49`）：
  - `adc.setup(pin[, atten_db])`（`atten_db`: `0|2|6|12`，默认 `12`）
  - `adc.read(pin)` → 原始 12-bit 整数
  - `adc.read_mv(pin)` → 校准后毫伏值
  - `adc.deinit(pin)` → 释放通道并复位引脚
- **`i2c`**（`cap: "i2c"`，仅开放 `bus = 1` / `2`，**绝对禁止 `bus = 0`（音频 ES8311 独占）**）：
  - `i2c.setup(bus, sda, scl[, freq_hz])`（默认 `100000` Hz）
  - `i2c.scan(bus)` → 返回应答的 7-bit 地址列表
  - `i2c.write(bus, addr, data)` / `i2c.read(bus, addr, len)`
  - `i2c.write_reg(bus, addr, reg, data)` / `i2c.read_reg(bus, addr, reg, len)`
  - `i2c.deinit(bus)` → 删除总线并复位 SDA/SCL 引脚
- **`spi`**（`cap: "spi"`，主机模式 `bus = 2` / `3`）：
  - `spi.setup(bus, {sck, mosi?, miso?, cs?, freq_hz?, mode?})`
  - `spi.transfer(bus, data)` → 返回等长接收字节串
  - `spi.write(bus, data)` / `spi.read(bus, len)`
  - `spi.deinit(bus)` → 释放总线并复位引脚
- **`uart`**（`cap: "uart"`，开放 `port = 1` / `2` / `3`，**绝对禁止 `port = 0`（控制台 UART0 独占）**）：
  - `uart.setup(port, {tx, rx, baud?, bits?, parity?, stop?})`
  - `uart.write(port, data)` / `uart.read(port, max_len[, timeout_ms])` / `uart.available(port)` / `uart.flush(port)`
  - `uart.deinit(port)` → 卸载驱动并复位 TX/RX 引脚
- **`rmt`**（`cap: "rmt"`，独立通道避开板载 `GPIO60` RGB）：
  - `rmt.setup_tx(pin[, res_hz])`
  - `rmt.write_pulses(pin, pulses)`（`{high_us, low_us, ...}`）
  - `rmt.ws2812(pin, rgb_list)`（外接任意数量 WS2812 灯珠）
  - `rmt.deinit(pin)` → 释放 RMT 通道并复位引脚
- **`pcnt`**（`cap: "pcnt"`，硬件脉冲计数/正交编码器）：
  - `pcnt.setup(unit, pin_a[, pin_b])`
  - `pcnt.read(unit)` / `pcnt.clear(unit)`
  - `pcnt.deinit(unit)` → 释放计数单元并复位引脚
- **`can`**（`cap: "can"`，TWAI 控制器 `bus = 0` / `1`）：
  - `can.setup(bus, {tx, rx, bitrate?})`（默认 `500000`）
  - `can.send(bus, id, data[, ext])` / `can.recv(bus[, timeout_ms])` → `{id, ext, data}` 或 `nil`
  - `can.deinit(bus)` → 停止卸载 TWAI 并复位 TX/RX 引脚
- 保留全部既有模块：`sys`, `json`, `led`（板载 `GPIO60`）, `audio`, `timer`, `kv`, `net`, `fs`。

### 4. 5 通道统一 CLI 路由器 + 双路由协议 + Lua 消息队列
- **统一消息队列 (`claw_msgq`) 与 Lua `cli` 模块（默认开放）**：
  - 有界并发环形队列（容量 32 条，单条 payload ≤1,024 B，满时返回 `"queue_full"`），每条记录包含 `{id, source, topic, payload, ts_ms}`。
  - Lua API：
    - `cli.recv([timeout_ms])` → 阻塞/让出等待一条消息表 `{id, source, topic, payload}`（超时返回 `nil`）
    - `cli.poll()` → 非阻塞取一条消息或 `nil`
    - `cli.reply(id, text)` → 按 `id` 路由将回复精准写回来源通道（UART/USB/TCP/WS/Web/Server）
    - `cli.send(text)` → 广播输出一行日志/事件到已连接 CLI 通道
- **双路由命令格式（所有 5 通道完全一致）**：
  - **给 C 系统执行的指令**（前缀 `cli ` 或 `sys `）：
    - `cli help`
    - `cli ls`（列出根目录主脚本、`Library/` 库及各自 `luac` 编译状态）
    - `cli put <root|lib> <name> <base64>`（单行上传小脚本并自动编译进 `luac` 分区）
    - `cli upload <root|lib> <name> <bytes> <crc32>` + `cli chunk <seq> <base64>` + `cli commit`（分片上传大脚本并自动编译进 `luac` 分区）
    - `cli compile [name]`（重编译指定或全部脚本至 `luac` 分区）
    - `cli rm <root|lib> <name>`（删除源码与对应 `luac` 字节码）
    - `cli run <name> [lane]`（在后台 Fleet Lane 启动主脚本） / `cli stop <lane|all>` / `cli lanes`
    - `cli exec <name> [args_json]`（同步单次执行主脚本并返回结果）
    - `cli pins`（输出全部 J2 引脚当前占用状态） / `cli pin_reset`（全引脚复位）
    - `cli bc`（输出 `luac` 字节码分区使用率与条目清单）
    - `sys info` / `sys eth` / `sys server [ws_url|off]` / `sys reboot`
  - **给 Lua 脚本执行的指令**（投入 `claw_msgq` 消息队列）：
    - 文本格式：`lua <topic> [payload]`
    - JSON 格式：`{"to":"lua","topic":"<topic>","payload":"<payload>"}`
    - 路由立即返回 `{"ok":true,"queued":true,"id":<msg_id>}`，后续 Lua 调用 `cli.reply(id, text)` 时异步推送 `{"from":"lua","id":<msg_id>,"reply":"<text>"}` 回原通道。
- **5 个物理/网络通道全部接入 `claw_cli_dispatch(source, line, reply_cb)`**：
  1. **UART0**：后台行读取任务（与 `ESP_LOG` 共存，识别 `cli `/`sys `/`lua `/`{"to":"lua"` 前缀行执行并回写 UART0）。
  2. **USB**：在现有 `ctrl_usb` 控制面增加统一 CLI 入口兼容（兼容既有帧同时直通 `claw_cli`）。
  3. **网口 + 局域网（RJ45 千兆以太网 YT8531 + Wi-Fi）**：
     - 启动 ESP32-S31 内置 EMAC（RGMII, YT8531 PHY, `MDC=5, MDIO=6, TX/RX=8..19`），自动 DHCP 获取 IP，与 Wi-Fi 并存；未插网线时静默待机不影响 Wi-Fi 与语音，严禁影响音频 I2S0 时钟。
     - 启动本地 TCP CLI 服务（端口 `2323`，支持最多 3 个并发客户端，行协议）+ HTTPS WebSocket `/ws/cli`（复用 443 TLS 端口）。
  4. **本地 Web HTTPS**：
     - `POST /api/qwen/cli`：执行任意单行 CLI 命令（支持 C 指令与 `lua ...` 队列指令，同步返回结果或异步拉取回显）。
     - `GET /api/qwen/cli/events`（或 `/ws/cli`）：拉取 Lua `cli.reply`/`cli.send` 输出。
     - `GET /api/qwen/pins`：返回 J2 25 根引脚实时归属与模式表。
     - `GET /api/qwen/bytecode`：返回 `luac` 字节码分区容量、已用字节与全部编译槽位清单。
     - `GET/POST /api/qwen/server`：读取/配置远端 CLI 服务器地址（`ws://`/`wss://`，存 NVS，明文 token 掩码回显）。
     - 既有 `/api/qwen/skills`、`/api/qwen/skill`、`/api/qwen/skill/run` 同步适配 `kind: "root" | "lib"`（兼容 `"script"` 别名）并在响应中返回 `bytecode_bytes` 与 `bytecode_ok`。
  5. **远端服务器通道 (`cli_server_client`)**：
     - 读取 NVS 中的 `cli_server_url`（可选 `cli_server_token`），若已配置则在 Wi-Fi 或 RJ45 任一网络就绪后建立 WebSocket 长连（指数退避重连 2s..60s），接收服务器下发的任意 CLI 指令（上传脚本/C 指令/Lua 队列指令）并将结果与 `cli.reply()` 回传给服务器。

### 5. S31 Web 控制台升级（PM 维护）
- 升级 `#skills` 页面：目录标签改为「根目录主脚本（`/`）」与「库目录（`Library/`）」；展示每个文件的 `luac` 字节码编译状态/体积；API 速查更新为完整 Arduino/RPi 风格外设清单；增加 **CLI 实时交互终端**（支持 C 指令与 `lua <topic> <payload>` 下发及回显）、**J2 25 脚实时引脚占用面板**（含一键全复位）与 **远端 CLI 服务器地址配置框**。
