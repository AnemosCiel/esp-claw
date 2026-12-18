# S31 内置 Lua 技能

模型可调用 `list_skills` 获取名称和用途；该查询不创建 Lua VM。模型也可直接调用 `skill_<name>`，具体选择依赖模型，现场效果待验。

| 技能 | 用途 |
| --- | --- |
| `local_time` | 北京时间，未同步时提示 |
| `device_status` | 运行时间和内存余量 |
| `light_scene` | 灯光场景和亮度 |

技能在构建时校验打包，设备不支持动态上传。源码位于 `application/edge_agent/components/qwen_realtime/lua/skills/`。每次调用独立 VM，通过 `args` 获取参数；可用接口为 `device.local_time()`、`device.uptime_s()`、`device.internal_free_kib()`、`device.psram_free_kib()` 和 `device.light(r, g, b)`。仅授权时可暂存一次灯光操作，成功后应用；不提供通用文件、网络或系统接口。

源码最多 4096 字节，堆上限 128 KiB、50000 条指令、100 ms 预算，返回 UTF-8 字符串最多 192 字节。参数为封闭对象，最多四项，支持有界整数、布尔及字符串枚举；不要放凭据。`qwen_skill` 的峰值仅为 Lua 分配，不是系统总峰值。修改技能需重新构建，并按项目 CI 验证。

## 最小技能例子

在技能目录建立 `uptime/SKILL.md`，名称须与目录一致。

```markdown
---
{
  "name": "uptime",
  "description": "查询设备运行秒数。",
  "realtime": {
    "parameters": {"type": "object", "properties": {}, "required": [], "additionalProperties": false}
  }
}
---

# 运行秒数

运行 `{CUR_SKILL_DIR}/scripts/main.lua` 查询运行秒数。
```

在 `uptime/scripts/main.lua` 填入

```lua
return tostring(device.uptime_s())
```

完成后重新构建并运行项目 CI，实板验证工具选择和回答。
