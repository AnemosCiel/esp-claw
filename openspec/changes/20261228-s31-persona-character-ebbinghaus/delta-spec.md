# Delta Spec: 人设与性格档案（QRP3）+ 艾宾浩斯遗忘曲线记忆 + 四音色独立人设

## REMOVED Requirements
- 移除旧 `QRP2` 10 条扁平无时间戳字符串数组 `memories[10][129]` 与仅 3 个音色（`Momo/Cici/Tina`）共享风格的设计。
- 移除自定义音色强行继承 `Momo` 语气人设的逻辑。

## ADDED Requirements

### 1. 性格与人设分层数据结构（`qr_profile_t` · `QRP3` · `DATA/profile/people.json`）
- **内在性格（跨音色共享，与记忆绑定）**：
  - `character[241]`：核心性格底色（默认：“本质善良真诚、重感情、有分寸感；无论戴上哪种表面人设，都只开无伤大雅的玩笑，绝不真正恶意嘲笑或刺痛对方。”）。
  - `growth[193]`：由记忆塑造的性格成长记录（默认：“在与你一次次交流和共同记忆中慢慢熟悉彼此，学会照顾你的习惯与情绪。”）。
- **四音色独立表面人设（`QR_STYLE_COUNT = 4`）**：
  - `qr_style_voices = {"Momo", "Cici", "Tina", "Custom"}`
  - `personas[4][193]`（每音色 192 B UTF-8 独立人设面具），内置默认值：
    - `Momo`：`自然灵动，和熟人偶尔轻轻嘴硬，关心藏在俏皮话里。`
    - `Cici`：`温柔从容，熟了会带一点善意的腹黑和无伤大雅的玩笑，绝不刺痛对方。`
    - `Tina`：`可爱活泼、元气明快，对方疲惫或需要安静时自动放轻声音。`
    - `Custom`：`傲娇黏人的猫娘人设，好奇爱撒娇但本质善良护短；说话自然带猫娘口癖（句尾常带“喵”“喵呜”“nya”，开心时偶尔自称本喵），不机械堆砌、不念动作旁白。`
  - 当 `cfg->custom_voice[0] != '\0'` 时，开机问候预取（`qr_prefetch_update`）与实时对话（`persona_instructions`）一律选中 `Custom`（索引 3）独立人设；否则按 `cfg->voice` 选中 `Momo`/`Cici`/`Tina`。

### 2. 艾宾浩斯遗忘曲线记忆引擎（外部 Flash `DATA/profile/people.json`）
- 每个成员槽位（`1..3`，`0` 仍为无私人记忆访客）保存最多 `QR_MEMORY_COUNT = 24` 条结构化记忆：
  - `text[129]`（单行 UTF-8，仍严格通过凭据敏感词过滤）
  - `created_at`（`int64_t` Unix 秒）
  - `last_seen_at`（`int64_t` 最近提及/强化 Unix 秒）
  - `stability_h`（`uint32_t` 稳定度 $S$，单位小时）
  - `recall_count`（`uint16_t` 强化次数）
  - `permanent`（`bool` 永久记忆标志）
- **遗忘曲线与强化晋升规则**：
  - 保持率 $R(\Delta t) = 1.0$（当 `permanent == true`），否则 $R(\Delta t) = \exp(-\Delta t_h / S)$（当 SNTP 未同步或时间戳为 0 时按 `100%` 保留不误删）。
  - 稳定度阶梯：
    - 首次会话自动沉淀：`recall_count = 1`, `stability_h = 12`
    - 首次主动/工具记录：`recall_count = 1`, `stability_h = 24`
    - `recall_count = 2` → `72 h`（3 天）
    - `recall_count = 3` → `168 h`（7 天）
    - `recall_count = 4` → `720 h`（30 天）
    - **`recall_count >= 5` 或显式 `pin` → 自动晋升 `permanent = true`（永久记忆，永不衰减，永久保存外部 Flash）**。
  - **自动遗忘淘汰**：加载/唤醒/写入时若时钟已同步，自动清除所有非永久且 $R < 0.20$ 的过期短期记忆；槽位满（24 条）写入新记忆时优先替换 $R$ 最低的非永久条目（绝不覆盖永久记忆）。
- **聊天内容自动记录与强化**：
  - 升级 `memory_manage` 工具支持 `op`: `"record"`（记录短期记忆，若已存在相同/高度重合条目则自动强化 `recall_count++`）、`"reinforce"`（按 `id` 强化已有记忆）、`"pin"`（直接写入或将已有 `id` 晋升为永久记忆）、`"update"`、`"delete"`、`"clear_all"`（仅本人本轮明确要求清空全部记忆时生效）。
  - 会话结束自动沉淀：非访客会话结束时，若本轮有实质用户聊天内容（长度 ≥12 字节且非纯寒暄/退场词）且本轮未主动写入记忆，自动将精简对话要点经凭据过滤后记为短期记忆（`S = 12h`）或强化相近条目，异步写入外部 Flash。
- **一键清除所有记忆**：
  - 支持清除指定成员记忆（`scope = "slot"`）或一键清除全部 3 个成员所有短期与永久记忆（`scope = "all"`），同时清空跨唤醒 RAM 历史缓冲，保留 `character`、`growth`、`personas[4]`、`relation`、`care`。

### 3. HTTPS `/api/qwen/profile` 契约（仅 TLS 443）
- 响应结构统一返回：
  `{ revision, active, slot, character, growth, personas: { Momo, Cici, Tina, Custom }, relation, care, memories: [{ id, text, created_at, last_seen_at, stability_h, recall_count, retention, permanent }] }`
- 支持 4 种 `op`：
  - `op: "read"`（可选 `slot`）：加载前先执行一次遗忘曲线评估并返回每条实时 `retention`（0..100 整数百分比）。
  - `op: "save"`：保存 `character`, `growth`, `personas`, `relation`, `care`, `activate`, `slot`, `sourceSlot`, `revision`。
  - `op: "memory_op"`：传 `slot`, `revision`, `action`（`"add" | "pin" | "reinforce" | "delete"`）, `text?`, `id?` → 原子更新外部 Flash 并返回最新档案。
  - `op: "clear_memories"`：传 `slot`, `revision`, `scope`（`"slot" | "all"`）→ 一键清除记忆并清空 RAM 跨唤醒历史，返回最新档案。

### 4. S31 Web 控制台「人设与性格档案」升级
- 标题与入口由「人设与记忆档案」更名为「人设与性格档案」（保留 `#persona` 路由）。
- 新增：核心性格底色 + 成长轨迹编辑区、4 音色独立表面人设（`Momo`/`Cici`/`Tina`/`Custom 猫娘`）编辑卡、艾宾浩斯记忆库面板（永久金标 + 短期保持率进度条 + 强化次数 + 单条置顶/强化/删除 + 新增输入框）以及醒目的「一键清除所有记忆」危险操作按钮（支持清当前成员或清全部成员，带确认提示）。
