# S31 内置 Lua 技能与脚本

Sprint A2 离线候选新增第七个内置技能 `skill_local_weather`，支持可选 `city` 和 `day`（`today`、`tomorrow`、`both`，默认 `today`）。城市优先级为本次指定（最多 48 个 UTF-8 字节）、默认城市（最多 63 个 UTF-8 字节）、IP 定位。Lua 将 WMO 代码转为中文天气摘要，失败时给出提示。调用方最多等待 5 秒，每个 HTTP 响应体上限为 4,096 字节。普通脚本不能使用 `device.weather`，会得到 `weather_denied`，也不能请求任意 URL。只有固件内置天气脚本和清单逐字节一致才获授权。不因同名授权。升级会在已播种 DATA 卷补齐新增技能，保留用户修改和删除标记。

该候选保留五个用户技能位及五个系统工具。仅可信天气技能的网络等待使用单独预算。天气摘要上限 320 字节，普通技能文本仍限 192 字节。七项技能、用户槽及系统工具仍受 8 KiB 工具清单和 24 KiB 更新预算约束，实板择技和网络表现待授权验证。

Wave 4 专用版新增系统工具 `memory_manage`、`set_volume`，不属于用户 Lua 技能；功能与验证边界见 [Wave 4](S31_wave4.md)。

## Wave 3 使用与恢复

Wave 3 的六个内置技能如下。Sprint A2 另增加上述天气技能。模型是否正确择技仍需实板验证。

| 技能 | 功能 | 参数和示例 |
| --- | --- | --- |
| `skill_local_time` | 北京时间 | 时间未同步时提示 |
| `skill_device_status` | 运行时间和内存 | 无参数 |
| `skill_light_scene` | 灯光场景 | 场景与亮度 |
| `skill_duration` | 时长拆分 | `seconds` 为 0～2147483647 整数，3661 返回“1小时1分钟1秒” |
| `skill_unit_convert` | 单位换算 | `value` 为 -100000～100000 整数，`mode` 为 `c_to_f`、`f_to_c`、`km_to_mi` 或 `mi_to_km` |
| `skill_percentage` | 百分比计算 | `amount` 为 0～10000000、`percent` 为 0～100 整数，`mode` 为 `portion` 或 `discount` |

最多五个用户技能位，工具预算另预留五个系统工具。`tools` JSON 上限 8 KiB，完整 `session.update` 上限 24 KiB。单个脚本或库最多 12 KiB，每个技能的脚本加全部库总计最多 12 KiB；每份清单最多 1 KiB、最多四个参数和四个库。新建名字限 1～32 位小写 ASCII 字母、数字、下划线，禁 `espclaw_` 前缀和 DOS 保留名；旧大写文件只按原拼写读取。源码为有效 UTF-8，无 BOM。

清单须在 `libs` 显式列出允许加载的库；无依赖时可省略或使用空数组。源码使用 `require("库名")`，未声明的库不能加载，已注册技能引用的库不能修改或删除，须先解除引用。用户不能用 `allow_light:true` 自授灯光权限。提交只编译检查，不执行源码；同名脚本、清单及依赖通过检查后才能注册。上传捕获停止代次，急停使旧代次失效，重新 arm 后旧工作不能提交。一次唤醒持有不可变快照，更新在下次唤醒可见；删除撤销旧快照对应技能，重建同名技能不复活旧快照。模型择技和物理撤权时序仍待实板验证。

可运行的配对示例，保存为 `demo_calc.lua`：

```lua
return tostring(args.x + 1)
```

保存为 `demo_calc.json`：

```json
{"name":"demo_calc","description":"Add one to x","libs":[],"realtime":{"parameters":{"type":"object","properties":{"x":{"type":"integer","minimum":0,"maximum":100}},"required":["x"],"additionalProperties":false}}}
```

传入 `{"x":41}` 返回字符串 `42`。以下在仓库根目录运行，需安装 `pyserial`；`COM12` 和路径仅是示例，先关闭其他占用端口的程序。新建使用版本 `0`，替换或删除前分别查询当前脚本与清单版本。

```powershell
python -B scripts/s31_lua.py --usb COM12 fleet script list
python -B scripts/s31_lua.py --usb COM12 fleet lib list
python -B scripts/s31_lua.py --usb COM12 fleet skill list
python -B scripts/s31_lua.py --usb COM12 fleet script upload demo_calc ./demo_calc.lua --expected-rev 0 --skill ./demo_calc.json --skill-rev 0
python -B scripts/s31_lua.py --usb COM12 fleet script info demo_calc
python -B scripts/s31_lua.py --usb COM12 fleet skill info demo_calc
python -B scripts/s31_lua.py --usb COM12 fleet script read demo_calc --output ./demo_calc-readback.lua
python -B scripts/s31_lua.py --usb COM12 fleet diag
python -B scripts/s31_lua.py --usb COM12 fleet all status
```

`--output` 创建不存在的文件，完整读取会核对 CRC。`fleet script read NAME OFFSET REV` 可读单块；`fleet script list CURSOR REV` 指定分页。独立文件可用 `fleet lib upload NAME FILE` 或 `fleet skill upload NAME FILE`，替换加 `--expected-rev REV`；配对替换需分别提供两个版本。删除配对使用 `fleet script delete NAME SCRIPT_REV SKILL_REV`，占位符必须换成实际版本。`fleet` 可省略。断线或丢 ACK 先重查，详见[控制协议](S31_control_protocol.md)。

离线 `--data-root` 仅操作电脑目录，支持脚本和库的创建及列举，不实现设备版本事务和技能配对。只有无卷才使用只读固件副本；先前卷已挂载后事务恢复失败时禁止回退旧技能，首次新目录事务的空基线自身 torn 时拒写。保留介质及诊断信息，停止写入，确认卷状态和备份后由授权人员处理；设备不自动格式化，也不能用首装 DATA 覆盖在用板。Host 端到端及模拟 3 MiB FatFs/WL 的入口见 [Wave 3](S31_wave3.md)，USB、声学和堆水位仍待实板验证。

> 以下为 Wave 2 历史记录；与上方现行接口冲突的内容不适用于 Wave 3。

模型可调用 `list_skills` 查询技能，此查询不启动 Lua VM。是否选择正确工具取决于模型，须实板验证。

后三项的源码当时同时作为本地脚本及库提供。脚本及库分别位于同一个 DATA 根目录下。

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

技能描述中的 `{CUR_SKILL_DIR}/scripts/espclaw_duration.lua` 等路径为构建时逻辑引用，`pack_skills.py` 将其映射到共享脚本和库源码并打包成受限技能。Wave 2 专用版启动时检查 DATA 种子标记，未完成时以仅创建方式补齐默认文件并写入标记，已有文件和删除墓碑不会被覆盖；标记完成后访问目录不会再次补种。保存脚本和库只增加文件，不会自动执行或注册为模型技能。设备使用已有 DATA 分区，挂载失败不会自动格式化。技能运行不依赖 DATA 分区。

## [Wave 2 historical] 本地 CLI

在仓库根目录执行。离线模式操作所指定的电脑目录，USB 模式使用设备串口，需要安装 `pyserial`。`COM12` 和源文件路径仅为示例。

```powershell
python -B scripts/s31_lua.py --usb COM12 fleet script list
python -B scripts/s31_lua.py --usb COM12 fleet lib list
python -B scripts/s31_lua.py --usb COM12 script-upload timer_demo path/to/timer_demo.lua
python -B scripts/s31_lua.py --usb COM12 lib-upload helper_demo path/to/helper_demo.lua
python -B scripts/s31_lua.py --data-root .ci/lua-demo fleet script list
python -B scripts/s31_lua.py --data-root .ci/lua-demo script-upload timer_demo path/to/timer_demo.lua
```

脚本保存为 `scripts/<名称>.lua`，库保存为 `scripts/lib/<名称>/init.lua`。名称匹配 `[A-Za-z0-9_]{1,32}`，例如 `1_Custom`；保留前缀 `espclaw_` 和 DOS 保留名称不可使用。文件为 1～12288 字节有效 UTF-8，不带 BOM；同名拒绝覆盖。CLI 读取源文件时会移除 BOM。专用版在启动阶段挂载并恢复已初始化 DATA，再按标记完成补种；未初始化或故障卷被拒绝且不自动格式化。USB 前关闭占用串口的监视器。当前设备控制仅经 Host 注入验证，USB 实板操作待验证。协议及其他接入方式见 [控制协议](S31_control_protocol.md) 和 [Wave 2 规格](S31_wave2.md)。

Wave 2 引擎配置四个后台 VM 和一个独立串行语音执行位。每次技能调用使用独立 VM，通过 `args` 获取参数。可用接口为 `device.local_time()`、`device.uptime_s()`、`device.internal_free_kib()`、`device.psram_free_kib()` 和 `device.light(r, g, b)`。仅授权时可暂存一次灯光操作，成功后应用；不提供通用文件、网络或系统接口。调度和取消的 Host 证据及实板边界见 [Wave 2 验证记录](../03_qa/bench/S31_wave2.md)。

Wave 2 的内置技能构建打包时源码最多 4096 字节，运行时源码准入上限为 12 KiB。语音执行位堆上限 128 KiB、50000 条指令、100 ms 预算，返回 UTF-8 字符串最多 192 字节。参数为封闭对象，最多四项，支持有界整数、布尔及字符串枚举。不要在参数中放凭据。`qwen_skill` 峰值仅代表 Lua VM 分配，不是系统总峰值。当时修改内置模型技能需重新构建并验证。
