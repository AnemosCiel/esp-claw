# 项目状态

- 更新：2026-12-15；分支 `feat/s31-qwen-realtime`；S31 阶段 1 软件实现及离线验收完成，未发布，待实板联调。
- 范围：ESP32-S31-Function-CoreBoard-1、Qwen Realtime 语音和本地配置；不含 Function Calling。
- 干净代码独立只读审查通过（79 文件，P0/P1/P2 各 0）；full 28/28 步通过，Host 1396/1396、UI 51/51；证据 `.ci/qa-clean-tx.json`。
- 交付以 `.ci/last-report.json` 中 `git_dirty=false` 且匹配当前 HEAD 的 PASS full 包为准；文档提交后重跑 full。
- 无 Key、默认关闭；Qwen 3.8 需业务空间专属 WSS 地址，配置修改后需重启。
- Qwen 配置使用 HTTPS 并核对证书指纹；无额外管理口令、NVS 默认未加密，仅可信隔离网络使用。
- 实板烧录、对话、AEC、抖动、插话、网络恢复、异常和掉电保持均待现场验收。
- 待办：由获授权人员备份旧数据后现场验证。未合入主干、未推送、未实板。
- 文档：[现场指南](../02_specs/S31_Qwen_guide.md)、[资源记录](../02_specs/S31_resource_budget.md)、[验收清单](../03_qa/S31_field_checklist.md)。
