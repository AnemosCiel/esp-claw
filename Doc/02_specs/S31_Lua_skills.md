# S31 内置 Lua 技能与脚本

模型可调用 `list_skills` 查询技能，此查询不启动 Lua VM。是否选择正确工具取决于模型，须实板验证。

| 技能 | 功能 | 参数和示例 |
| --- | --- | --- |
| `skill_local_time` | 北京时间 | 时间未同步时提示 |
| `skill_device_status` | 运行时间和内存 | 无参数 |
| `skill_light_scene` | 灯光场景 | 场景与亮度 |
| `skill_duration` | 时长拆分 | `seconds` 为 0～2147483647 整数，3661 返回“1小时1分钟1秒” |
| `skill_unit_convert` | 单位换算 | `value` 为 -100000～100000 整数，`mode` 为 `c_to_f`、`f_to_c`、`km_to_mi` 或 `mi_to_km`。25 摄氏度返回“77.00华氏度” |
| `skill_percentage` | 百分比计算 | `amount` 为 0～10000000 整数，`percent` 为 0～100 整数，`mode` 为 `portion` 或 `discount`。199 的 20% 折扣返回“折后金额159.20” |

后三项的源码同时作为本地脚本及库提供。默认无参数运行脚本时使用表中示例。脚本及库分别位于同一个 DATA 根目录下。

```text
DATA/scripts/
  espclaw_duration.lua
  espclaw_units.lua
  espclaw_percent.lua
  lib/espclaw_duration/init.lua
  lib/espclaw_units/init.lua
  lib/espclaw_percent/init.lua
```

`require("lib.espclaw_duration")` 提供 `split(seconds)` 和 `format(seconds)`。`require("lib.espclaw_units")` 提供 `convert(value, mode)` 和 `format(value, mode)`。`require("lib.espclaw_percent")` 提供 `calculate(amount, rate, mode)` 和 `format(amount, rate, mode)`。`split` 返回时、分、秒三个整数。单位换算和百分比的数值计算结果以百分之一为单位，格式函数返回可读字符串。

在 `scripts` 目录使用标准 Lua 5.3 或更新版本，可直接调用库。

```lua
local duration = require("lib.espclaw_duration")
print(duration.format(3661))
```

技能描述中的 `{CUR_SKILL_DIR}/scripts/espclaw_duration.lua` 等路径为构建时逻辑引用，`pack_skills.py` 将其映射到共享脚本和库源码并打包成受限技能。访问脚本目录时，缺少的内置文件会补齐，已有文件不会覆盖。保存脚本和库只增加文件，不会自动执行或注册为模型技能。设备使用已有 DATA 分区，挂载失败不会自动格式化。技能运行不依赖 DATA 分区。

## 本地 CLI

在仓库根目录执行。离线模式操作所指定的电脑目录，USB 模式使用设备串口，需要安装 `pyserial`。`COM12` 和源文件路径仅为示例。

```powershell
python -B scripts/s31_lua.py --data-root .ci/lua-demo list
python -B scripts/s31_lua.py --data-root .ci/lua-demo save-script timer_demo path/to/timer_demo.lua
python -B scripts/s31_lua.py --data-root .ci/lua-demo save-lib helper_demo path/to/helper_demo.lua
python -B scripts/s31_lua.py --port COM12 list
python -B scripts/s31_lua.py --port COM12 save-script timer_demo path/to/timer_demo.lua
python -B scripts/s31_lua.py --port COM12 save-lib helper_demo path/to/helper_demo.lua
```

列表中的 `S` 是脚本，`L` 是库。脚本保存为 `scripts/<名称>.lua`，库保存为 `scripts/lib/<名称>/init.lua`。名称长度为 1～32 字符，使用小写字母、数字和下划线，以字母开头，`espclaw_` 前缀及 DOS 保留名称不可使用。源文件为 1～4096 字节有效 UTF-8 文本，不带 BOM。同名文件拒绝覆盖。首次有效 CLI 操作挂载已初始化的 storage FAT 并补缺，空卷拒绝且不会格式化。使用 USB 前关闭占用串口的监视器。设备 USB 操作及保存后的行为仍需实板验证。

每次技能调用独立 VM，通过 `args` 获取参数。可用接口为 `device.local_time()`、`device.uptime_s()`、`device.internal_free_kib()`、`device.psram_free_kib()` 和 `device.light(r, g, b)`。仅授权时可暂存一次灯光操作，成功后应用；不提供通用文件、网络或系统接口。

技能源码最多 4096 字节，堆上限 128 KiB、50000 条指令、100 ms 预算，返回 UTF-8 字符串最多 192 字节。参数为封闭对象，最多四项，支持有界整数、布尔及字符串枚举。不要在参数中放凭据。`qwen_skill` 峰值仅代表 Lua VM 分配，不是系统总峰值。修改模型技能需重新构建并验证。
