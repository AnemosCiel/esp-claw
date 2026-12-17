# 项目状态

2026-12-17 · 分支 `feat/s31-qwen-realtime` · 代码 `a68065ae`。

- 离线 MN7 唤醒“大小姐”，首唤不播“在哦”，接说优先；单喊停顿约 416 ms 后将固件内 832 ms 合成唤醒词上传作为模型输入，同会话以当前音色回应。失败短音；三条本地“你说”仅用于打断。
- 播放期支持插话，增加纯回声保护及跨唤醒 `interrupt_totals`；计数重启清零。用户报告无人说话偶发中断，Host 已复现同步或延迟一帧纯回声误判并加保护，尚不能认定为现场唯一原因。
- 净树 fast 36/36 PASS，66.875 秒，Host 132641，OTA 72.12%、DIRAM 22.06%：`.ci/qa-a68065ae-fast.json`。frontend 12/12、33.515 秒、713+774，执行时工作区有改动：`.ci/qa-wake-chat-frontend.json`。
- 20:43 授权升级，COM3 S31 16 MiB，应用写入 `ota_1`、选择 seq6，ROM 校验通过，seq5 保留；未写 NVS、未备份旧版。启动匹配，HTTPS 指纹匹配，sleeping / Tina / 3.8 / server_vad，新计数均为零。现场细节见 `Doc/03_qa/S31_field_checklist.md`。
- 延长监测 85.3 秒，boot_id 稳定，应用仅启动一次，无应用后 ROM 重启或故障标记，`app_boot_verified=true`；20:45:38 sleeping、未触发云端会话、七计数为 0。证据 `.ci/field-a68065ae/boot-confirmation.json`、`after-observe.json`。
- 新机模型地址默认空，须填写北京工作空间专属地址及 Key；更换主机重填 Key。NVS 未加密，管理仅限可信隔离网络。模型可按语境调用 `end_conversation`，播完待机。
- 云端交互、首唤及打断听感、回声保护待现场验证；不以 Host 结果代替实板验收。
- 日常仅做针对检查或单版本 fast；烧录、擦除、合主干及推送须明确授权。升级核对活动槽，首装包与升级清单不可混用；不切换开发电脑网络，勿记录凭据。
