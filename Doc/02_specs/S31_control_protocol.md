# S31 外部控制协议

## 接入与会话

外部控制面向电脑 USB/以太网、安卓平板 UART/BLE 及云端以太网/Wi-Fi。目前仅有 USB 适配钩子，其余为预留接入点；Wave 2 控制路径经 Host 注入验证，USB 板级路径尚待验证。BLE 接入层须按协商 MTU 分片并按序重组字节流。网络控制默认不开放。未来接入须由外部授权连接，云端采用安全出站连接。这些是接入约定，并非已实现功能。

会话由可信接入层在连接建立时提供授权，报文不能自行授权。每连接独立会话，共享工作区须串行调度。断开关闭会话并清除未完成上传。空闲 10 秒清除未完成请求及上传状态。发送失败关闭会话。

## 报文与列表

协议为 UTF-8 NDJSON，一行一请求、一行一响应。请求包含 `v`、`request_id`、`method`、`params`，版本为 1。以下是请求示例。

请求最多 4096 字节，响应最多 8192 字节，均不含行尾 LF。`request_id` 长度 1～48，字符为 ASCII 字母、数字、下划线、连字符、点或冒号。解码后的原始命令最多 2176 字节。

```json
{"v":1,"request_id":"r1","method":"device.info","params":{}}
{"v":1,"request_id":"r2","method":"fleet.command","params":{"parts":["c2NyaXB0IGxpc3Q="]}}
```

`parts` 是命令 UTF-8 字节的标准 Base64，按 120 字符切分。除末段外每段恰为 120 字符。上述命令为 `script list`。成功响应含 `v`、对应 `request_id`、`ok:true` 和 `result`。协议错误含 `ok:false` 与 `error`。命令级错误可能位于成功响应的 `result.error`，必须同时检查。设备信息含 `phase`、`firmware` 和 `code`，不构成网络认证。

Wave 2 的 USB 会话优先将 `fleet.command` 路由至运行时。当前支持 `kill-all`、`all stop`、`arm`、`all arm`、`all status` 及 `instance 1..4 start/stop/get`；未识别命令回落文件 CLI。终止已锁存与所有任务和输出已静止是两个状态，须查询 `quiescent`。完整命令与测试边界见 [Wave 2 规格](S31_wave2.md)。

列表成功响应示例

```json
{"v":1,"request_id":"r2","ok":true,"result":{"selected":"","scripts":["demo"]}}
{"v":1,"request_id":"r3","ok":true,"result":{"libraries":["helper"]}}
```

## 上传

脚本或库上传使用 `script` / `lib` 的 `begin 名称 字节数 CRC32`、`data 偏移 十六进制数据`、`commit`。每步等待响应，begin/data 的 `offset` 是已接收字节数 ACK，commit 返回名称和源字节数。超时或响应异常时结果未知，应断开重连并列表核对后再决定是否重试。

此接口仅兼容 EdgeCraft 相关命令的特定子集，不表示完整兼容。用户文件最大 12288 字节，保存不自动执行或注册技能。内置技能仍受独立 4096 字节源码及沙箱限制。使用示例见 [Lua 技能](S31_Lua_skills.md)。

上传时序以文件 `abc` 的 3 字节为例。每行命令均分别编码为 `fleet.command` 请求并等待对应响应，CRC32 为 8 位十六进制，每次 data 最多 1024 字节原始数据。

```text
script begin demo 3 352441c2  → result {"offset":0}
script data 0 616263          → result {"offset":3}
script commit                 → result {"name":"demo","source_bytes":3}
```

## 板级与客户端

板级在启动适配器前调用 `s31_control_init()`，每个已授权连接调用 `s31_control_open(s, transport, authorized, send, ctx)`，随后调用 `control_feed` 传入字节和时间，断开调用 `control_close`。每会话仅一个调用者。当前 USB `ctrl_cmd` 任务位于 Core 0，优先级 3，使用 32 KiB PSRAM 栈；平台 mutex 保护设备标识初始化，DATA 变更经内部栈单写者处理。`main/realtime_control.c` 实现会话，`main/realtime_control_platform.c` 提供设备标识和工作区，`main/realtime_lua_cli.c` 提供 USB 适配钩子。原生 USB 独占、独立接收及拥塞时绕过慢命令的急停路径留待 Wave 3 验证。

外部 Python 客户端可复用 `scripts/s31_lua.py` 的 `Client(stream)`。stream 由调用者建立和授权，read/write 均须配置有限超时。无需启动新服务。

```python
from scripts.s31_lua import Client
client = Client(stream)  # 已授权且有读写超时的双向流
print(client.list_files("script"))
client.upload("script", "demo", b"print(1)\n")
```
