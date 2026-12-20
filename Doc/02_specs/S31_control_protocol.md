# S31 外部控制协议

## Wave 3 版本化接口

仅 `CONFIG_QWEN_REALTIME_ONLY=y` 专用版接入新控制面：原生 USB Serial/JTAG 独占，UART0 输出原始日志。使用 `device.info` 握手后发送 `fleet.command`；断线、发送失败或失去 ACK 后重新连接并握手，先查目录、版本、长度和 CRC，必要时完整读回比对，不得盲发 begin、commit 或 delete。Python 客户端对可确认的 commit 丢回执会重连核对，否则报告 `UNKNOWN_RESULT`。`all stop` / `kill-all` 走急停快路径并取消上传；`all status` 的 `latched` 不代表 `quiescent`，静止后方可 `all arm`。旧上传不能续传。

协议为 UTF-8 NDJSON，一行请求对应一行响应。请求含 `v:1`、`request_id`、`method` 和 `params`。请求最多 4096 字节、响应最多 8192 字节，不含 LF；`request_id` 为 1～48 个 ASCII 字母、数字、下划线、连字符、点或冒号。解码后命令最多 2176 字节。`parts` 是命令 UTF-8 字节的标准 Base64，按 120 字符分段，除最后一段外每段均为 120 字符。

```json
{"v":1,"request_id":"r1","method":"device.info","params":{}}
{"v":1,"request_id":"r2","method":"fleet.command","params":{"parts":["c2NyaXB0IGxpc3Q="]}}
```

第二行命令为 `script list`。成功响应含对应 `request_id`、`ok:true` 和 `result`；外层错误示例 `{"v":1,"request_id":"r2","ok":false,"error":{"code":"HANDSHAKE_REQUIRED","message":"HANDSHAKE_REQUIRED"}}`，命令级错误示例 `{"v":1,"request_id":"r2","ok":true,"result":{"error":"no_upload"}}`，必须检查两层。可信接入层负责授权，报文不能自行授权。

串口进程关闭再打开不等于设备检测到物理断连，不能假定设备端残帧或上传已清除。字节流 SDK 在首次及重新握手前发送 `!` 后跟 LF（`!\n`）作废残帧，并按本次 `request_id` 过滤残留响应行；仍须检查握手结果。设备信息不构成网络认证。

`instance N set SCRIPT` 在 RAM 配置实例 1～4 的脚本，`get` / `status` 返回配置和运行状态；`start` 使用配置，`start SCRIPT` 只临时覆盖本次运行，`stop` 请求停止。启动时重新读取并编译。`cap list [cursor [rev]]` 分页查询能力，后续页携带目录版本。编译使用最多 96 KiB 的受限分配和 25 ms 预算，有界 reader 检查停止代次；可能返回 `compile_memory`、`compile_timeout` 或取消错误，时间预算不构成物理实时性保证。

`K` 为 `script`、`lib` 或 `skill`（清单）。文件与目录 `rev` 为十进制字符串，命令参数使用相应十进制文本；`crc32` 为原始字节的标准 CRC32，八位十六进制。

| 命令 | 返回字段 |
| --- | --- |
| `K list [cursor [rev]]` | `items` 各项为 `name`、`rev`、`source_bytes`、`crc32`；`next` 为数字游标，0 表示结束；`rev` 为目录版本。另有 `scripts`、`libraries` 或 `skills` 名称数组，脚本另有空字符串 `selected`。每页最多 12 项；后续页携带先前 `next` 和同一目录 `rev`，冲突则从头重查。 |
| `K info NAME` | `name`、文件 `rev`、`source_bytes`、`crc32`。 |
| `K read NAME OFFSET REV` | 上述字段加数字 `offset`、十六进制 `data`、数字 `next`；每块最多 1024 字节，读取至 `source_bytes`，固定版本并校验完整长度和 CRC。 |

新建与修改使用小写名称；历史大写文件仅按原拼写精确 `info/read`，不能按大小写别名改写或删除。单文件上传依次发送 `K begin NAME BYTES CRC32 [EXPECTED_REV]`、`K data OFFSET HEX`、`K commit`；省略版本或 `0` 表示仅创建，替换使用当前版本，`K abort` 取消。begin/data 的 `offset` 是已收字节数，commit 返回文件元数据。

脚本与同名清单配对时，脚本数据全部发送后清单偏移从零开始；实际超过 1024 字节时分块：

```text
script begin NAME SCRIPT_BYTES SCRIPT_CRC SCRIPT_REV skill SKILL_BYTES SKILL_CRC SKILL_REV
script data 0 SCRIPT_HEX
skill data 0 SKILL_HEX
script commit
```

两个预期版本分别对应各文件，新建填 `0`。删除单文件使用 `K delete NAME REV`，删除配对脚本须使用 `script delete NAME SCRIPT_REV SKILL_REV`，两者从各自 `info` 查询；成功返回 `deleted:true` 与新目录 `rev`。

`diag [cursor]` 和 `monitor [cursor]` 返回十进制字符串 `cursor`、`more`、`overflow`、`lost`、`heap`、`audio` 和 `events`；事件仅包含固定类别、序号和时间，不回传脚本、命令正文、凭据或对话。`lost` 表示事件已被环形缓冲覆盖。示例与权限限制见 [Lua 指南](S31_Lua_skills.md)。

> 以下为 Wave 2 历史记录；与上方现行接口冲突的内容不适用于 Wave 3。

## [Wave 2 historical] 接入与会话

Wave 2 时外部控制面向电脑 USB/以太网、安卓平板 UART/BLE 及云端以太网/Wi-Fi，只有 USB 适配钩子；控制路径经 Host 注入验证。BLE 接入层须按协商 MTU 分片并按序重组字节流。网络控制默认不开放。未来接入须由外部授权连接，云端采用安全出站连接。这些是接入约定，并非已实现功能。

会话由可信接入层在连接建立时提供授权，报文不能自行授权。每连接独立会话，共享工作区须串行调度。断开关闭会话并清除未完成上传。空闲 10 秒清除未完成请求及上传状态。发送失败关闭会话。

## [Wave 2 historical] 报文与列表

Wave 2 的 USB 会话优先将 `fleet.command` 路由至运行时，未识别命令回落文件 CLI。完整历史命令与测试边界见 [Wave 2 规格](S31_wave2.md)。

列表成功响应示例

```json
{"v":1,"request_id":"r2","ok":true,"result":{"selected":"","scripts":["demo"]}}
{"v":1,"request_id":"r3","ok":true,"result":{"libraries":["helper"]}}
```

## [Wave 2 historical] 上传

脚本或库上传使用 `script` / `lib` 的 `begin 名称 字节数 CRC32`、`data 偏移 十六进制数据`、`commit`。每步等待响应，begin/data 的 `offset` 是已接收字节数 ACK，commit 返回名称和源字节数。超时或响应异常时结果未知，应断开重连并列表核对后再决定是否重试。

此接口仅兼容 EdgeCraft 相关命令的特定子集，不表示完整兼容。用户文件最大 12288 字节，保存不自动执行或注册技能。内置技能仍受独立 4096 字节源码及沙箱限制。使用示例见 [Lua 技能](S31_Lua_skills.md)。

上传时序以文件 `abc` 的 3 字节为例。每行命令均分别编码为 `fleet.command` 请求并等待对应响应，CRC32 为 8 位十六进制，每次 data 最多 1024 字节原始数据。

```text
script begin demo 3 352441c2  → result {"offset":0}
script data 0 616263          → result {"offset":3}
script commit                 → result {"name":"demo","source_bytes":3}
```

## [Wave 2 historical] 板级与客户端

板级在启动适配器前调用 `s31_control_init()`，每个已授权连接调用 `s31_control_open(s, transport, authorized, send, ctx)`，随后调用 `control_feed` 传入字节和时间，断开调用 `control_close`。每会话仅一个调用者。当前 USB `ctrl_cmd` 任务位于 Core 0，优先级 3，使用 32 KiB PSRAM 栈；平台 mutex 保护设备标识初始化，DATA 变更经内部栈单写者处理。`main/realtime_control.c` 实现会话，`main/realtime_control_platform.c` 提供设备标识和工作区，`main/realtime_lua_cli.c` 提供 USB 适配钩子。原生 USB 独占、独立接收及拥塞时绕过慢命令的急停路径留待 Wave 3 验证。

外部 Python 客户端可复用 `scripts/s31_lua.py` 的 `Client(stream)`。stream 由调用者建立和授权，read/write 均须配置有限超时。无需启动新服务。

```python
from scripts.s31_lua import Client
client = Client(stream)  # 已授权且有读写超时的双向流
print(client.list_files("script"))
client.upload("script", "demo", b"print(1)\n")
```
