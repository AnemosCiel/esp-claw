# S31 Wave 3：控制面与技能目录

本页介绍 Wave 3 结构和验证入口；不表示验收或放行。协议字段和操作示例见[控制协议](S31_control_protocol.md)及 [Lua 技能指南](S31_Lua_skills.md)。

仅 `CONFIG_QWEN_REALTIME_ONLY=y` 的专用版链接 `control_plane`、`skill_registry` 和专用能力。UART0 输出原始日志，原生 USB Serial/JTAG 供控制面独占。接收、工作和发送分离，`all stop` 有急停快路径并取消未完成上传；断线后需重新握手。`diag` 和 `monitor` 输出脱敏事件及聚合指标。Qwen 音频仍独占其硬件。

单写者事务和版本比较保护脚本、库和清单，脚本可与同名清单原子提交。注册只编译校验而不执行；唤醒获取不可变快照，更新在下次唤醒可见，删除撤销旧快照的调用资格。只有无卷才使用只读固件副本；此前已挂载的卷事务恢复失败不得回退旧技能。首次新目录事务的空基线本身发生 torn 时拒绝写入。

Host 端到端入口为 [run.py](../../tests/s31_wave3/e2e/run.py)，[scenarios.py](../../tests/s31_wave3/e2e/scenarios.py) 定义场景；测试包含模拟 3 MiB FatFs/WL，不是物理 Flash 或 USB 测试。实板 USB、声学和系统堆水位仍待验证，具体验收结论由独立 QA 记录。

在仓库根目录可使用以下入口；运行前需具备相应 Host 编译工具和 ESP-IDF，输出目录须可写：

```powershell
python -B tests/s31_wave3/e2e/run.py --out .ci/wave3-manual-e2e
python -B tests/s31_wave3/store/run.py
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/ci.ps1 -Mode fast
```

端到端输出目录包含报告和模拟镜像；统一脚本结果见 `.ci/last-report.json`。这些入口不代替实板验收。
