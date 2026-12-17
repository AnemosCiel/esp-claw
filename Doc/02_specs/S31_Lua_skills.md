# S31 内置 Lua 技能

用户问“你都会什么”时，模型可调用 `list_skills` 查询名称和用途，结果交回模型组织回答。该查询不创建 Lua VM，也没有 `qwen_skill` VM 日志。模型可根据语义直接调用 `skill_<name>`，无需先查询。脚本返回单个 UTF-8 字符串，最多 192 字节，设备将结果交给模型继续回答。模型择技和现场效果待验证。

| 试说 | 可能调用 | 预期 |
| --- | --- | --- |
| 现在几点 | `skill_local_time` | 返回北京时间或时钟未同步 |
| 设备还有多少内存 | `skill_device_status` | 返回运行时间与内存余量 |
| 我想看书，灯光调到四成 | `skill_light_scene` | 阅读场景，亮度 40% |

## 新增最小技能

在 `application/edge_agent/components/qwen_realtime/lua/skills/` 下建立 `uptime` 目录，内容仅含以下两个文件。

`uptime/SKILL.md`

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

`uptime/scripts/main.lua`

```lua
return tostring(device.uptime_s())
```

构建时校验并打包，执行 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast`，固件需重新编译。设备不支持动态上传脚本。`SKILL.md` 使用 JSON frontmatter，目录名和 `name` 一致，正文一个标题并引用脚本。参数为封闭对象，最多四项，支持有界整数、布尔和字符串枚举。字段不要放凭据。

每次技能调用使用独立 VM，参数通过 `args` 表读取。设备接口为 `device.local_time()`、`device.uptime_s()`、`device.internal_free_kib()`、`device.psram_free_kib()`、`device.light(r, g, b)`。仅 `allow_light` 为 true 时可暂存一次灯光操作，成功后应用。源码最多 4096 字节，堆上限 128 KiB，指令上限 50000，时间预算 100 ms。不要依赖通用文件、网络或系统接口。`qwen_skill` 日志包含名称、结果和 Lua 峰值分配，不代表系统总峰值。
