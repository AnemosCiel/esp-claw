# Delta Spec: 单文件 `--[[@skill]]` 技能与统一 Lua / C++ API

## REMOVED Requirements
- **双文件技能存储与校验**：移除 `skills/<name>.json`、`SKILL.md`、`pack_skills.py`、27 KB `skill_registry/manifest.c` 及“DATA 与 Flash 逐字节一致才授予 `trusted`”机制。
- **硬编码技能名权限白名单**：移除 `qr_lua.c` / `skill_registry` 中按 `"local_weather"` / `"timer_alarm"` / `"wake_guard"` / `"light_scene"` 名称硬编码授权的逻辑，统一改为 `@skill.caps` 声明式能力注入。
- **冗余旧示例/算术内置技能**：仅保留真正贴合硬件与生活场景的单文件内置 `.lua` 技能（`local_weather`、`timer_alarm`、`wake_guard`、`light_scene`、`device_status`、`local_time`），删除无实际语音价值的占位演示脚本（如旧 `duration` / `percentage` / `unit_convert`）。

## ADDED Requirements

### 1. 单文件 `.lua` 与 `--[[@skill]]` 静态头规范
- 存储路径（位于 `DATA` 根目录下，通过 `claw_paths` 获取）：
  - `scripts/<name>.lua`：可执行脚本或 AI 技能（`name` 匹配 `^[a-z][a-z0-9_]{0,31}$`，单文件最大 `12,288 B` UTF-8）。
  - `lib/<name>.lua`：可被 `require("<name>")` 引用的公共 Lua 库，**永不扫描为 AI 技能**。
- **暴露给 AI 的唯一条件**：`scripts/<name>.lua` 头部（允许前置 UTF-8 BOM、空白与普通 `--` 单行注释）包含 `--[[@skill ... ]]` 合法 JSON 块，且 `enabled` 不为 `false`。
- C 静态解析器在不启动 Lua VM 的前提下提取 JSON 字段：
  - `desc`（string，必填，1–256 B）：工具描述，直接映射到 Qwen `function.description`。
  - `params`（object，可选，默认 `{}`，最多 8 个参数）：每项支持 `type`（`"string"|"integer"|"number"|"boolean"`）、可选 `desc`、`enum`（字符串数组）、`min`、`max`。
  - `required`（string[]，可选，默认 `[]`）：必填参数名列表。
  - `caps`（string[]，可选，默认 `[]`）：请求注入的 C/C++ 能力模块名列表（取值限于已注册能力名 `["led","audio","timer","kv","net","fs","gpio"]`）。
  - `enabled`（boolean，可选，默认 `true`）：设为 `false` 时保留文件但不暴露给 AI。
- 技能上限：单板最多同时向 Qwen 注册 `16` 个启用中的 AI 技能（受 `QR_TOOLS_MAX_BYTES = 8192` 线预算约束，超出按名称排序截断并记录诊断）。

### 2. 统一声明式 C / C++ → Lua API 注册表（`claw_lua_api`）
- 提供 C 兼容头文件（`extern "C"` 安全，支持 C 与 C++ 驱动直接注册）：
  - `claw_lua_module_t`：`{ name, cap_bit, mode_mask, open_fn }`，通过统一模块注册表一次注册，Voice 语音沙箱与 Fleet 后台沙箱按 `mode_mask` 与 `grants` 自动绑定。
- **默认开放（无需 `caps`）**：
  - 安全基础库：`math`、`string`、`table`、`tostring`、`tonumber`、`type`、`pairs`、`ipairs`、`next`、`select`、`pcall`、`xpcall`、`error`。
  - 严禁开放：`os`、`io`、`debug`、`package`、`dofile`、`loadfile`、`load`、`collectgarbage`。
  - `require(mod)`：仅允许加载 `DATA/lib/<mod>.lua`（`mod` 严格校验 `^[a-z][a-z0-9_]{0,31}$`，同次运行按模块缓存，禁止循环依赖与路径穿越）。
  - `json.encode(val)` / `json.decode(str)`：基于 `cJSON` 实现（深度上限 8）。
  - `sys`：`sys.time()`（返回 `"YYYY-MM-DD HH:MM:SS"` 或 `nil`）、`sys.uptime_ms()`、`sys.mem()`（返回 `{internal_free_kb, psram_free_kb}`）、`sys.wifi()`（返回 `{connected, ip, ssid}`，不含密码）、`sys.log(...)`（记录单条裁剪日志供试跑回显和串口输出）。
- **按 `caps` 声明注入的能力模块**：
  - `"led"` → `led.set(r,g,b)`、`led.off()`、`led.blink(r,g,b,ms)`（经 `engine_output_begin/end` 保护）。
  - `"audio"` → `audio.volume([level])`（无参读取，有参 0..100 设置）、`audio.mute(bool)`、`audio.beep(kind)`（`"tool"|"sleep"|"fault"|"alarm"`）、`audio.wake_guard(mode[, minutes])`（`"strict"|"normal"`）。严禁暴露 I2C0/I2S0/ES8311/PA。
  - `"timer"` → `timer.set(seconds, label)`、`timer.list()`、`timer.cancel(id)`；Fleet 模式另开放 `timer.sleep_ms(ms)`。
  - `"kv"` → `kv.get(key)`、`kv.set(key, val)`、`kv.del(key)`（按脚本名 `script:<name>:<key>` 自动隔离，值上限 1024 B，Voice 与 Fleet 通用）。
  - `"net"` →
    - `net.http(method, url[, opts])`：`method` 限 `"GET"|"POST"|"PUT"|"DELETE"`，`url` 限 `http://` 或 `https://`，`opts` 可选 `{headers, body, timeout_ms}`（超时上限 6000 ms，响应体上限 8192 B，挂起 Lua 指令超时但不突破总截止时间，响应语音打断取消），返回 `{status, body}` 或 `nil, err`。
    - `net.weather([city])`：复用内置高德封装（C 层代填 NVS 中的 `amap_key`，永不向 Lua 暴露明文 Key），返回既有天气表或 `nil, err`。
  - `"fs"` → `fs.read(rel)`、`fs.write(rel, data)`、`fs.delete(rel)`、`fs.list([dir])`：严格限定在 `DATA/user/` 子目录内（拒绝 `..`、绝对路径、符号链接，单文件上限 8192 B）。
  - `"gpio"` → `gpio.mode(pin, mode)`（`"in"|"out"|"in_pullup"|"in_pulldown"`）、`gpio.read(pin)`、`gpio.write(pin, level)`、`pwm.set(pin, freq_hz, duty_pct)`、`pwm.stop(pin)`：
    - **硬编码白名单保护**：仅允许 `board_profile.h` 声明的 `board_gpio_user_allowed(pin) == true` 引脚；编译期 `_Static_assert` 保证 I2C0 (`50,51`)、I2S0 (`52..56`)、PA (`57`)、RGB (`60`)、UART0/USB/Flash/PSRAM/Strapping 引脚绝不在白名单内；非法引脚一律报错 `"pin_denied"`。

### 3. HTTPS 技能热管理与试跑 API（仅 TLS 443）
- `GET /api/qwen/skills`：返回 `{ "caps": [...], "items": [...] }`（含 `scripts/*.lua` 与 `lib/*.lua` 列表、解析状态与元信息）。
- `GET /api/qwen/skill?kind=script|lib&name=<stem>`：返回指定 `.lua` 源码与解析结果。
- `POST /api/qwen/skill`：接收 `{ "kind", "name", "source" }`，执行 Lua 语法编译校验 +（若为 `script` 且含 `@skill`）头校验，通过后原子写盘并立即热刷新 `skill_registry`（下次唤醒免重启生效）。
- `DELETE /api/qwen/skill?kind=script|lib&name=<stem>`：删除指定文件并热刷新 `skill_registry`。
- `POST /api/qwen/skill/run`：接收 `{ "name", "args"?, "source"? }`，使用统一 Lua 沙箱在板端即时执行（提供 `source` 时直接试跑未保存草稿），返回 `{ "ok", "result", "error", "elapsed_ms", "peak_bytes", "logs" }`。

### 4. S31 Web 控制台新增第 4 页「技能工坊」（`#skills`）
- 在 `RealtimeApp.tsx` 侧栏新增 `#skills` 入口（与 `#wifi` / `#tasks` / `#voice` 统一暗色战术终端风格）。
- 支持：按「AI 技能 / 本地脚本 / Lib 库」分组浏览、新建 `.lua` 模板（自带 `--[[@skill]]` 骨架）、源码编辑、一键切换 `enabled` 暴露开关、保存热加载、删除、以及带 JSON 参数输入与 `logs`/耗时/内存回显的在线一键试跑面板。

## MODIFIED Requirements
- **内置技能开机同步**：启动时若 `DATA/scripts/<builtin>.lua` 缺失或内置版本号变更，以单文件 `.lua` 写入默认内置技能（尊重用户手动编辑；提供 Web/API 恢复默认或直接编辑覆盖）。
- **Voice 工具结果回传**：Lua 脚本返回 `string`（上限 512 B UTF-8）直接作为工具结果送回 Qwen；支持最多 50,000 Lua 指令步数，纯脚本超时 300 ms，含 `net` 能力时总壁钟上限 6,500 ms。
