# S31 Qwen Realtime 现场指南

> 一页配置和自动重启已实现，实板对话待验收；既往 QA 不代表当前版本通过。交付以匹配当前 HEAD 且 `git_dirty=false` 的 `.ci/last-report.json` PASS full 报告为准。禁止记录真实 Key、Wi-Fi 密码或敏感对话。

## 链路与硬件映射

ESP32-S31-Function-CoreBoard-1 v1.0 的 Qwen 服务独占 I2C0、I2S0、ES8311 和 PA。ES8311 为 I2S 从机，音频工作时必须保持时钟运行，使用 16 kHz、16 位立体声。MCU 保留左槽麦克风采样，在内存中用延迟对齐后的播放参考填充右槽，组成 `MR` 输入。服务使用 ESP-SR 2.6.2 独立 MR FD LOW_COST AEC，默认参考延迟 80 ms，实际声学延迟和消回声效果待测。

| 信号 | GPIO / 地址 |
| --- | --- |
| I2C SDA / SCL | 51 / 50 |
| ES8311 I2C 地址 | `0x18`（7 位） |
| I2S MCLK / BCLK / WS | 52 / 53 / 55 |
| I2S DOUT / DIN | 56 / 54 |
| NS4150B PA 使能 | 57，高电平有效 |
| D7 板载 WS2812 数据 | 60，RMT TX |

板级映射见 `application/edge_agent/boards/espressif/esp32_s31_coreboard1/` 下的 `qr_board.h`、`board_peripherals.yaml` 及 `board_devices.yaml`。下文源码均相对于 `application/edge_agent/components/qwen_realtime/`。

- `net/qr_protocol.c` 的 `qr_session_update` 为 Qwen 3.8 请求 24 kHz、3.5 Omni Flash / Plus 请求 16 kHz 下行。声纹模式 Qwen Audio 3.1 发送 PCM 格式，`qr_session_reset` 初始按 24 kHz 接收。以 `session.updated` 的有效回显及诊断核对，`accept_output` 只接受 16 或 24 kHz，未回显采样率时沿用初始值。上行为 16 kHz 单声道；多轮连续播放断音须实板验证。
- `audio/qr_audio_board.c` 初始化 I2S。`audio/qr_audio_dsp.c` 的 `qr_render_block` 对 16 kHz 直接应用增益，24 kHz 先应用增益再跨块 3:2 转为 16 kHz。Serena 与徐小俏（`xuxiaoqiao_v3.1`）使用内置达妮娅调音，其他音色及本地提示音跳过均衡。`audio/qr_audio.c` 中 DAC 与 AEC 参考使用同一份实播样本。详见[资源记录](S31_resource_budget.md)。

## 一阶段配置与验收

1. 首次使用手机连接设备热点，默认名称形如 `esp-claw-XXXXXX`，实际热点信息以串口为准；在可信隔离网络内使用串口 115200 查看热点信息与 `HTTPS certificate SHA-256`，打开 `https://192.168.4.1/#qwen`。在浏览器证书详情逐位核对 SHA-256 与串口指纹，不一致或无法确认即停止，勿输入 Key。自签证书会触发警告；证书变化须重新核对。无需经过通用向导，也不要切换开发电脑 Wi-Fi。
2. 在 EdgeCraft 风格配置页填写 Wi-Fi、有效的北京百炼 API Key 和与该 Key 匹配的业务空间 ID，选择模型与音色后保存、启用并重启。可手动扫描附近网络，也可手填；STA 名称限 1–31 字节。可保留热点策略，选择 STA 或 AP+STA；仅 AP 须单独确认。已联网可保留 Wi-Fi，也可只保存网络。保留高级设置，旧网页兼容；不移植监控功能。
3. 新出厂或空配置默认 `qwen3.8-omni-flash-realtime`、Momo、`semantic_vad`；3.8 可选 Momo、Cici、Tina，3.5 可选 Momo、Tina。3.8 需要对应业务空间专属地址。已有 V1/V2 合法配置保留其模型、地址及音色（包括 V1 Tina/Serena），不自动切换账号或模型；切换主机时须重新填写 Key，服务不会自动回退。参考[音色列表](https://help.aliyun.com/zh/model-studio/omni-voice-list)和[客户端事件](https://help.aliyun.com/zh/model-studio/client-events)。
4. 重启并联网后，确认页面显示“等待唤醒”，说固定唤醒词“千问大小姐”，听到本地应答后再提问。听到与问题对应且可辨认的语音回答才算一阶段达标；新旧唤醒词均尚待实板验证。失败时记录脱敏状态及现象，不记录凭据或对话内容。

配置和扫描仅经 HTTPS；网络与语音保存及重启不是事务，中途失败可能部分保存，按提示检查后重试。HTTP 不接受 Qwen 配置，HTTPS 不可用时停止。未增加管理口令且 NVS 默认未加密；仅可信隔离网络使用。唤醒进入会话后麦克风音频上传，日志可能含敏感信息。

网页运行状态中的模型来自 HTTPS `/api/status` 的 `qwen_model`，表示本次已启动服务采用的配置，等待唤醒时仍可显示。空字符串表示没有运行的服务，旧版固件或 HTTP 页面可能不提供该字段；页面区分未启用、旧版未报告和保存后未重启。编辑中的表单值和已保存但尚未重启的值不表示已生效。实际调用、免费额度抵扣与费用以百炼控制台记录为准，模型名称本身不能证明已使用免费额度。历史 `41e80c90` 干净 full、compat 离线验证不覆盖当前候选；最终验收以匹配提交的干净报告为准，实板和账单待核对。

## 人格和用户档案（候选，待验收）

茉兔有统一的原创人格底色，细腻温和、慢热、有主见，偶有善意的小心思；参考达妮娅的气质，不复制人物剧情。Momo 偏自然活泼，Cici 温柔且偶有小心思，Tina 可爱元气；切换音色只改变表达，不改变人格、关系或记忆。设备不识别用户身份，由人手动选择三个档案之一；每人独立保存关系、情绪与陪伴以及四条记忆，不设称呼字段，“以后叫我”不写入档案。访客使用共同底色和当前音色表达，不带入其他人的私人档案。当前心情以当下表达为先，普通闲聊不会自动记住。

配网页保留 Wi-Fi、Key、模型、音色等配置以及人设入口，不展示私人档案内容。在可信隔离网络打开 HTTPS 的 `#persona`，查看茉兔 Momo、绵绵 Cici、甜甜 Tina 三张纯文字卡，无角色图。点击仅选卡，使用“选用并返回配网”；页面始终提示“返回后保存并重启，音色才会生效。”，仅当所选音色不同于已保存音色时并列显示两者，例如“已保存 · Momo　已选 · Cici”。3.5 不可选 Cici，声纹模式禁止切换音色。自定义默认收起，主动打开后才按需读取档案；可填写当前音色的全局表达补充，其他内容折叠填写，三种音色各最多 96 UTF-8 字节。

选择档案只改变正在查看的内容，“只保存修改”不改变当前使用者，“保存并切换”经确认后切换。网页可修改或清空内容，每人最多四条记忆，写满后须先修改或遗忘，不会自动覆盖。会话进行中不能保存，结束后重试；其他页面更新导致冲突时，先自行保留未保存内容，再刷新检查并重新提交。档案保存后下次唤醒生效，音色设置仍按原有保存及重启流程生效。

明确的中文语音指令示例包括“请记住我们的相处方式是轻松一点”“请记住我难过时想让你先听我说”“请记住我喜欢喝茶”“请把第2条记忆改成我喜欢红茶”“请忘记第二条记忆”“请忘记我的情绪备注”。修改指定记忆要求该位置已有内容且不重复，四条已满时新增会被拒绝；识别和指令范围有限，请在网页核对。普通表达如“今天很难过”不会直接保存。最终识别和完整回答播放结束后，变更在会话结束时提交；取消的轮次不保存，断线或异常时未完成内容可能丢失，重连后检查网页，不应仅凭模型回答认定保存成功。声纹模式可能无法提供所需的识别事件，优先通过网页管理。

每次 WSS 会话的去重过滤为 8192 bit，极长且高频的会话可能保守跳过记忆写入；下一次会话重置。遇到未保存内容时，在会话结束后用网页核对并按需补录。

存档是设备本机 NVS 记录，不随音色切换；其内容不等于仅本地处理。唤醒进入会话后，共同人格、当前音色表达和当前选中档案作为背景通过 WSS 发送百炼，麦克风音频也会上行；其他音色表达及其他私人档案不作为当前会话背景。HTTPS 管理没有登录、NVS 默认未加密，访问限可信隔离网，勿存放密钥、密码或敏感信息。专用版不挂载旧 identity/soul/user/MEMORY 文件，也不自动迁移它们。兼容构建的档案接口由 Qwen 功能和 HTTPS 服务启用情况决定，需针对实际配置核验；不能将构建通过等同于接口或实板通过。

## 已配置设备升级

已配置 `9d187e4a` 的设备请勿直接运行全包 `@flash_args`，以免覆盖数据。升级前复验最终包、实际启动槽和分区布局，获授权并完整备份校验后，可优先仅更新应用。覆盖正在使用的槽存在断电风险。重新保存 V2 配置后的回退限制见下文。

`.ci/qa-upgrade/compare.log` 记录 `9d187e4a` 与 `e44aeeb6` 前序候选的出厂 FAT 132+7 个文件路径、长度和内容哈希一致，bootloader、分区表和 ota_data_initial 相同。最终包与实际设备需分别核验。

## 首次安装或迁移

- 先获取最终 QA 通过的完整包与 SHA-256；本地脚本的包位于 `.ci/packages/` 对应目录或 zip，报告为 `.ci/last-report.json`。包名、摘要及最终结果以交付报告为准；本指南不预设已通过。
- 首次切换及写入 `ota_0` 前由获授权人员备份并验证完整 16 MiB flash，确认板型、串口和完整 `flash_args`；全包可能覆盖旧项目数据，旧 NVS 不保证兼容。此前 EdgeCraft 参考分区表在 `0x8000`、`factory` 在 `0x10000`，与新固件分区表 `0x9000`、`ota_0` `0x20000` 不兼容。首次安装或迁移使用核验后的完整包，禁止沿用旧偏移只写单个应用；无授权不得烧录或擦除。
- 仅首次安装或迁移时，从核验后的完整包解压目录，在 ESP-IDF Shell 人工执行：

  ```powershell
  python -m esptool --chip esp32s31 --port COMx --no-stub write-flash "@flash_args"
  ```

  `COMx` 替换为实际端口；以包内完整 `flash_args` 为准，不自行拼写偏移。烧后用串口监视器观察启动并核对证书指纹，再配置、重启，按 [现场验收清单](../03_qa/S31_field_checklist.md) 记录。工程内 `idf.py flash` 使用本地构建结果，不能视为已核验交付包。

## 唤醒、连续对话和灯控（待实板验证）

待机由本地中文 MultiNet7 识别唯一固定唤醒词“千问大小姐”（`qian wen da xiao jie`），不可编辑；“茉兔”和 Momo 不再是唤醒词，待机音频不上云。会话就绪后目标播放所选 Momo/Cici/Tina 的本地“在哦”或“你说”；六条官方音色素材已获授权生成并核听，实板播放待验。低层兼容旧音色的 80 ms 提示音。播放回答时本地识别“等一下”“暂停”“停一下”以停止播放，其他声音不上行，单字“停”未启用；该机制不区分特定人。停止交谈和播放约 30 秒后自动回到待机。新旧唤醒词、打断时机、尾音、首字截断、视频和儿童声音及误触均须现场验证。

六条应答由 24 kHz 转为 16 kHz 单声道 PCM16 WAV，固定增益并去除前后静音；“在哦”/“你说”时长分别为 Momo 624/624 ms、Cici 768/768 ms、Tina 576/480 ms。QRA1 包含头共 31696 字节；正式 fast/full/compat CI 将校验六条完整性，结果以最终 `.ci/last-report.json` 为准。

`scripts/render_s31_ack.py` 用于经明确授权的素材生成，会访问云服务并可能产生费用；要求显式 `--allow-billing`、业务空间、输入及 `.ci` 内输出目录，支持按音色和事件选择，已存在完整输出会跳过。密钥通过标准输入或环境变量提供，勿写入命令、文档或版本库；生成与转换结束后核听、校验并走离线 CI，CI 本身不调用云服务。

- 说“就聊到这吧”或“关机”，模型可调用 `end_conversation` 退回待机，板子仍通电，灯色保持不变。
- 说“把灯调成蓝色”或“关灯”，模型可调用 `set_light`。D7 的 RGB 最大分量超过 64 时按比例缩至 64，三分量全零关灯。实现见 `qr_dialog_poll`、`qr_dispatch_tools` 和 `qr_light.c` 的 `qr_light_set`。
- 调音采用百炼女声与板端均衡，依据用户提供的视频分析 411.2 秒、比较 21 个候选。见 `.ci/voice-qa/fit.json` 和 `scripts/voice_profile.py`。没有复刻角色原声，交付包不附参考录音。

## 可选“只回应我”与配置升级

声纹筛选默认关闭，不建议用它防背景音，也不保证只响应某一人。启用后使用北京地域 `qwen-audio-3.1-realtime-flash`、`smart_turn_v2` 和默认徐小俏。提供本人单人 16 kHz WAV 或 PCM 录音的有效 HTTPS 地址，确保百炼可读取。浏览器“准备参考录音”仅在本机转换、试听和下载，限 8 MiB、60 秒，不自动上传或登记。自行托管后再粘贴链接，保护好访问参数，过期须更新。

云端在会话中仍会收到周围声音并筛选，可能产生费用，不能用于身份鉴权。需同时收到会话确认和配对的声纹注册完成事件才放行。失败时不会自动切换为普通模式，请检查链接、音频和模型后重新唤醒。见 `config/qr_config.c` 的 `qr_config_prepare`、`qr_config_valid`，以及 `net/qr_protocol.c` 的 `registration` 和 `qr_session_receive`。

升级前备份并验证完整 flash。历史 `06bd330f` 对 V1 以下原出厂组合曾在内存中将 Tina 改为 Serena；当前候选不再执行此迁移，保留有效的已存音色。

- 地址为 `wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.5-omni-flash-realtime`。
- 模型为 `qwen3.5-omni-flash-realtime`，音色为 Tina，断句为 `server_vad`。

保存后同一 NVS 键写入 V2，直接退回旧固件无法读取这份配置，须准备恢复备份或重新配置。升级与回退待实板验证。

## 现场诊断

先记录 `Session ready` 中实际采用的上下行采样率，再按 `turn=` 和时间对照以下脱敏数据。现场另记从提问结束到听见回答的时长及断音感受。日志中的采样率不能单独证明云端是否显式回显，计数也不能单独判定断音原因。

- `up_dropped` 和 `up_read_gap` 分别表示上行丢帧和最长取帧间隔。
- `max audio delta gap`、`max_send`、`max_queue`、`max_handler` 分别用于检查下行音频事件间隔、发送、排队及处理耗时。
- `underflow` / `overflow` 记录播放欠载或溢出，`session closed` 中的 `vad_interrupts` 可帮助区分插话打断与缓冲不足。

“最近一次对话”通过既有 HTTPS `GET /api/qwen-realtime` 的可选 `diagnostics` 获取，手动刷新，仅数值，不写 NVS、不含内容。字段为 `output_hz`、`connections`、`vad_interrupts`、`max_gap_ms`、`dropped_frames`、`stalls`、`stall_ms`、`worst_stall_ms`、`overflows`。各轮结算，物理唤醒清零、重连累积、休眠保留；首次成功就绪前 `output_hz=0`。`stall_ms` 和 `worst_stall_ms` 按开始播放后缺块等待的 16 ms 帧计，不含首播、正常结束和打断本身，不可直接视为扬声器物理静音时长。实现依据 `qr_diag.h` 的 `qr_diag_t` 和 `qwen_realtime.c` 的 `qr_diag_wake`、`qr_diag_connected`、`qr_diag_turn`、`qr_diag_audio`。

脱敏前端检查见 `.ci/qa-browser-diag/run.log`。页面仍轮询 `/api/status`，诊断通过手动刷新获取；`26e73c74` 干净 full 32/32 已通过，后续交付以对应 HEAD 的 `.ci/last-report.json` 中 `git_dirty=false`、PASS full 为准，现场验证待完成。

后续包比对 `.ci/qa-upgrade-26e/compare.log` 通过，`9d187e4a` 对 `26e73c74` 的 ZIP 12/12、清单 11/11、镜像 6/6；system 132 项和 storage 7 项路径及内容一致，分区、引导和初始 OTA 一致，差异为 FAT 卷 ID 和 WL 元数据。实际操作仍须授权、完整备份校验并核验活动槽。

诊断新增 `wake_state`，0 未唤醒、1 等待、2 就绪、3 空闲待机、4 工具结束、5 失败。`last_issue` 为本次唤醒最近问题，0 无、1 Wi-Fi、2 时钟、3 DNS、4 链路、5 鉴权、6 限额、7 声纹、8 握手、9 回复、10 发送、11 接收、12 本地、13 地址。恢复后历史问题仍保留，不能把它当当前故障；诊断重启丢失，无原始文本。手动刷新诊断，原有 `/api/status` 仍自动轮询。普通离线唤醒和可选本人云端筛选各自独立，现场待验。实现见 `qr_diag.h` 的枚举和 `qr_diag_issue`、`qr_diag_connected`。

排查时先确认待机或唤醒状态、Wi-Fi 与时钟，再查看最近问题和是否已恢复，记录脱敏数值与时间；失败、已恢复历史和正常待机分别判断，不记录参考音频地址或原始会话。
