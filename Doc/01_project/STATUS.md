# 项目状态

2026-12-19 06:56（UTC+8）· 分支 `feat/s31-qwen-realtime` · 现板 `94244d19`。

- 现板 `94244d19`，reviewer PASS，净树 fast 45/45、36.14 秒，Host 133530（cache 43），应用 3,877,040 B，仅调整缓存弱起音保留。06:54:42 升级至 `ota_0` seq13，保留 seq12，ROM 双校验通过，未写 NVS。启动 QA 7/7，预取发布，实际声学听感待判定。见 `.ci/qa-94244d19-fast.json`。

- 历史版本 `8e26a38f` 上电后符合条件时最多静默预取一次问候，保持待机监听。净树 fast 45/45 PASS、36.25 秒，Host 133512（net 3136、greeting 32），应用 3,876,896 B，占 OTA 73.95%。reviewer PASS，3 条 ESP-IDF 蓝牙 Kconfig NOTE，见 `.ci/qa-8e26a38f-fast.json`。抢占与失败回退待实板验证。

- 历史 `8e26a38f` 于 06:41:46 升级至 `ota_1` seq12，ROM 应用及选择扇区校验通过，保留 `ota_0` seq11，未写 NVS。启动第 5.58 秒记录 `boot_prefetch=published elapsed_ms=1865`，音色 Momo，板端待机稳定。独立启动 QA PASS，7/7 逐字节一致，启动槽与 ELF 匹配，HTTPS 启动 ID 稳定。见 `.ci/field-8e26a38f/`。
- 06:43 两次缓存命中，识别至首写 I2S 435 / 312 ms，两轮 idle timeout 均发布刷新，异常计数为零，第二轮有三次普通回复。用户反馈速度快但开头疑似缺失，根因未定，声学待验。见 `.ci/field-8e26a38f/wake-live.jsonl`。

- 06:07 授权升级 `e5f333bb` 至 `ota_0` seq11，ROM 应用及首选择扇区校验通过，保留 `ota_1` seq10，未写 NVS。启动观察 17.05 秒，HTTPS 指纹匹配，状态 sleeping。独立 QA 核对现场文件与 CI 一致 7/7，启动槽和 ELF 一致。见 `.ci/field-e5f333bb/`。
- 上一版两次走云端，识别到首写 I2S 为 1864 / 1608 ms。首轮 `result=transcript` 未发布并经 `end_tool` 结束，第二轮 `idle_timeout` 后 `result=published`，缓存已刷新。两轮 VAD 打断、缓冲满及收发超时均为零。见 `.ci/field-e5f333bb/wake-live.jsonl`。实际声学延迟和直接接话待验。
- 05:55 上一版 `83c6cec6` 本次命中本地缓存，从离线识别成功到首写 I2S 为 440 ms，会话就绪晚于该日志约 388 ms。结束时缓存刷新成功，无收发超时。非声学延迟，见 `.ci/field-83c6cec6/wake-speed.jsonl`。
- 上一版 `e5f333bb` 净树 fast 45/45 PASS、41.344 秒，Host 133464（audio 127279），reviewer PASS，见 `.ci/qa-e5f333bb-fast.json`。命中后计时与 DMA 清理重叠，满足 256 ms 和清理后 4 帧连续静音方可提前播放，疑似接话或采集异常退回原 8 帧。理论最多节省 128 ms，声学效果和直接接话待实板验证。

- 05:48 授权升级 S31 16 MiB：`ota_1` seq10，保留原 `ota_0` seq9；ROM 应用及选择扇区校验通过，未写 NVS、未备份旧版。启动观察 17.08 秒，HTTPS 指纹匹配，sleeping，音色仅报告 `other`。见 `.ci/field-83c6cec6/`。独立 QA 复核启动及待机 PASS，5/5 文件字节比对通过。
- `83c6cec6` 干净 fast 45/45 PASS、31.422 秒，Host 133409（audio 127224、cache 25、greeting 18、net 3102），见 `.ci/qa-83c6cec6-fast.json`。独立 reviewer 复核 PASS，单条 PSRAM 滚动问候待实板验收。当前每次待机单喊仍可能产生一次云端问候费用。
- `77eebf92` 净树 fast 45/45 PASS，31.70 秒，Host 133433，OTA 74.63%，独立审查通过，见 `.ci/qa-77eebf92-fast.json`。
- 历史 `77eebf92`：21:42（UTC+8）授权升级 COM3 S31 16 MiB，保留 `ota_1` seq8，切换 `ota_0` seq9，ROM 双校验通过。未写 NVS，未备份旧版。COM4 观察 17 秒仅一次启动，HTTPS 两次指纹匹配，独立 QA 复核通过。证据见 `.ci/field-77eebf92/`。
- 离线 MN7 唤醒“大小姐”，首唤不播“在哦”，接说优先；单喊静音观察窗 256 ms 与建连并行，并非延迟承诺；合并发送合成唤醒词。人设提示“大小姐”是她的固定昵称，平时自称“我”，短应并优先接话。失败短音；三条本地“你说”仅用于打断。
- 播放期支持插话，增加纯回声保护及跨唤醒 `interrupt_totals`；计数重启清零。用户报告无人说话偶发中断，Host 已复现同步或延迟一帧纯回声误判并加保护，尚不能认定为现场唯一原因。
- 现场 `66f2a7ee` 连喊未唤醒，五次离线命中均被 0.92 阈值拒绝；修复 `34312d5e` 净树 fast 35/35 PASS、24.157 秒，Host 132797（音频 127191），审查通过：`.ci/qa-34312d5e-fast.json`。修复版已上板，真人声学待测。
- 历史版本 `66f2a7ee` 净树 fast 35/35 PASS，27.92 秒，Host 132789，应用 3783488 B，DIRAM 111120/503744；3 条 IDF 蓝牙 Kconfig 提示，reviewer PASS：`.ci/qa-66f2a7ee-fast.json`。该版现场发生误拒，见上条。
- 历史净树 fast 36/36 PASS，66.875 秒，Host 132641，OTA 72.12%、DIRAM 22.06%：`.ci/qa-a68065ae-fast.json`。frontend 12/12、33.515 秒、713+774，执行时工作区有改动：`.ci/qa-wake-chat-frontend.json`。
- 历史 20:43 授权升级，COM3 S31 16 MiB，应用写入 `ota_1`、选择 seq6，ROM 校验通过，seq5 保留；未写 NVS、未备份旧版。启动匹配，HTTPS 指纹匹配，sleeping / Tina / 3.8 / server_vad，新计数均为零。现场细节见 `Doc/03_qa/S31_field_checklist.md`。
- 历史延长监测 85.3 秒，boot_id 稳定，应用仅启动一次，无应用后 ROM 重启或故障标记，`app_boot_verified=true`；20:45:38 sleeping、未触发云端会话、七计数为 0。证据 `.ci/field-a68065ae/boot-confirmation.json`、`after-observe.json`。
- 21:15 授权升级 COM3：原 `ota_1` seq6 保留，新应用写 `ota_0` 后选 seq7，ROM 校验通过；未写 NVS，按要求未备份旧版。启动 17.1 秒无故障，HTTPS 固定证书复核通过，sleeping；QA 只读 PASS。证据 `.ci/field-66f2a7ee/boot-summary.json`、`status-summary.json`。
- 21:19 修复版写入 `ota_1`（0x520000），选择扇区 0x11000 更新 seq8，保留 seq7；ROM 双校验通过、未写 NVS。启动一次、17 秒无故障；三次固定证书 HTTPS 通过，sleeping，计数零。证据 `.ci/field-34312d5e/boot-summary.json`、`status-summary.json`。
- 旧版 `34312d5e` 唤醒至首写 I2S 两次 3928 / 1960 ms，非声学时延。第二次恢复待机，卡顿/丢帧/打断为零。听感、漏唤和视频误唤待验。证据 `.ci/field-34312d5e/wake-speed-{before,events,after}.json`。
- 历史候选 `4ef968d3` 未上板。净树 fast 37/37 PASS、157.891 秒、Host 132801，reviewer 无阻断：`.ci/qa-4ef968d3-fast.json`。合成词裁静音、发送及短时 TLS 票据优化，收益待实测。
- 新机模型地址默认空，须填写北京工作空间专属地址及 Key；更换主机重填 Key。NVS 未加密，管理仅限可信隔离网络。模型可按语境调用 `end_conversation`，播完待机。
- 21:46、21:51 两次离线唤醒成功，走云端至首写 I2S 分别为 2248 / 1977 ms，用户反馈唤醒响应偏慢。模型两次选用时间技能并执行成功，播报内容、其他技能、打断听感及回声保护待验。
- 21:49 缓存已挂载并准备就绪，两类短句均为零。slot 0 补充失败一次，符合 5 分钟退避。21:52 slot 1 补充也失败，退避 600 秒，缓存仍为空，未见收发超时，原因待查。证据见 `.ci/field-77eebf92/{wake-live,cache-state}.jsonl`。
- 日常仅做针对检查或单版本 fast；烧录、擦除、合主干及推送须明确授权。升级核对活动槽，首装包与升级清单不可混用；不切换开发电脑网络，勿记录凭据。
