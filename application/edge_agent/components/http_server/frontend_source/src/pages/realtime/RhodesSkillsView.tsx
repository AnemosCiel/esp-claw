import { createEffect, createMemo, createSignal, For, onMount, Show } from 'solid-js';
import {
  deleteQwenSkill,
  fetchQwenSkill,
  fetchQwenSkills,
  runQwenSkill,
  saveQwenSkill,
  type QwenSkillKind,
  type QwenSkillMeta,
  type QwenSkillRunResult,
} from '../../api/client';
import { Banner } from '../../components/ui/Banner';
import { currentLocale } from '../../i18n';
import { useDirtyTracker } from '../../state/dirty';

type FilterKind = 'all' | 'exposed' | 'hidden' | 'lib';

const SKILL_TEMPLATE = (name: string) => `--[[@skill
{
  "desc": "简述该技能的用途（AI 会根据这句话决定何时调用）",
  "params": {
    "text": { "type": "string", "desc": "可选输入文本" }
  },
  "required": [],
  "caps": []
}
]]

sys.log("running ${name}")
local msg = args.text or "你好"
return "已执行 ${name}：" .. tostring(msg)
`;

const LIB_TEMPLATE = (name: string) => `-- 公共库 lib/${name}.lua（永不暴露给 AI，供脚本 require("${name}") 调用）
local M = {}

function M.hello(who)
  return "hello " .. tostring(who or "world")
end

return M
`;

const API_CHEATSHEET = [
  ['基础库', 'math, string, table, json.encode/decode, require("lib")'],
  ['sys', 'sys.time(), sys.uptime_ms(), sys.mem(), sys.wifi(), sys.log(...)'],
  ['led', 'caps:["led"] → led.set(r,g,b), led.off(), led.blink(r,g,b,ms)'],
  ['audio', 'caps:["audio"] → audio.volume([v]), audio.mute(b), audio.beep(k), audio.wake_guard(m,min)'],
  ['timer', 'caps:["timer"] → timer.set(sec,label), timer.list(), timer.cancel(id)'],
  ['kv', 'caps:["kv"] → kv.get(k), kv.set(k,v), kv.del(k)'],
  ['net', 'caps:["net"] → net.http(method,url,opts), net.weather([city])'],
  ['fs', 'caps:["fs"] → fs.read(p), fs.write(p,s), fs.delete(p), fs.list([d]) (限 DATA/user/)'],
  ['gpio', 'caps:["gpio"] → gpio.mode/read/write, pwm.set/stop (仅板级安全引脚白名单)'],
];

function buildDefaultArgs(item?: QwenSkillMeta | null): string {
  if (!item || !item.params || !Object.keys(item.params).length) return '{}';
  const obj: Record<string, unknown> = {};
  for (const [k, spec] of Object.entries(item.params)) {
    if (spec.enum && spec.enum.length) obj[k] = spec.enum[0];
    else if (spec.type === 'integer' || spec.type === 'number') obj[k] = spec.min ?? 1;
    else if (spec.type === 'boolean') obj[k] = true;
    else obj[k] = '';
  }
  return JSON.stringify(obj, null, 2);
}

export function RhodesSkillsView(props: { onCountChange?: (exposed: number) => void }) {
  const zh = () => currentLocale() === 'zh-cn';
  const httpsReady = () => window.location.protocol === 'https:';

  const [items, setItems] = createSignal<QwenSkillMeta[]>([]);
  const [availableCaps, setAvailableCaps] = createSignal<string[]>([]);
  const [filter, setFilter] = createSignal<FilterKind>('all');
  const [loadingList, setLoadingList] = createSignal(false);
  const [loadingSource, setLoadingSource] = createSignal(false);

  const [selectedKind, setSelectedKind] = createSignal<QwenSkillKind>('script');
  const [selectedName, setSelectedName] = createSignal('');
  const [isNew, setIsNew] = createSignal(false);
  const [source, setSource] = createSignal('');
  const [savedSource, setSavedSource] = createSignal('');

  const [creating, setCreating] = createSignal(false);
  const [newKind, setNewKind] = createSignal<QwenSkillKind>('script');
  const [newName, setNewName] = createSignal('');

  const [argsJson, setArgsJson] = createSignal('{}');
  const [saving, setSaving] = createSignal(false);
  const [deleting, setDeleting] = createSignal(false);
  const [running, setRunning] = createSignal(false);
  const [runResult, setRunResult] = createSignal<QwenSkillRunResult | null>(null);
  const [showDocs, setShowDocs] = createSignal(false);
  const [notice, setNotice] = createSignal<{ kind: 'success' | 'error' | 'info'; message: string } | null>(null);

  const dirty = createMemo(() => !!selectedName() && (isNew() || source() !== savedSource()));
  useDirtyTracker('skills', dirty);

  const selectedMeta = createMemo(() =>
    items().find((it) => it.kind === selectedKind() && it.name === selectedName()) || null,
  );

  const exposedCount = createMemo(() => items().filter((it) => it.exposed).length);
  createEffect(() => props.onCountChange?.(exposedCount()));

  const filteredItems = createMemo(() => {
    const f = filter();
    return items().filter((it) => {
      if (f === 'exposed') return it.kind === 'script' && it.exposed;
      if (f === 'hidden') return it.kind === 'script' && !it.exposed;
      if (f === 'lib') return it.kind === 'lib';
      return true;
    });
  });

  const sourceBytes = createMemo(() => new TextEncoder().encode(source()).length);

  async function refreshList(keepSelection = true) {
    if (!httpsReady()) return;
    setLoadingList(true);
    try {
      const res = await fetchQwenSkills();
      setItems(res.items || []);
      setAvailableCaps(res.caps || []);
      if (!keepSelection || !selectedName()) {
        const first = (res.items || [])[0];
        if (first) await openItem(first.kind, first.name, first);
      }
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setLoadingList(false);
    }
  }

  async function openItem(kind: QwenSkillKind, name: string, metaHint?: QwenSkillMeta) {
    setLoadingSource(true);
    setNotice(null);
    setRunResult(null);
    setCreating(false);
    setIsNew(false);
    try {
      const detail = await fetchQwenSkill(kind, name);
      setSelectedKind(detail.kind);
      setSelectedName(detail.name);
      setSource(detail.source);
      setSavedSource(detail.source);
      const meta = metaHint || items().find((x) => x.kind === kind && x.name === name);
      setArgsJson(buildDefaultArgs(meta || { ...detail, size: detail.size || 0 }));
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setLoadingSource(false);
    }
  }

  function startCreate() {
    const stem = newName().trim().toLowerCase();
    if (!/^[a-z][a-z0-9_]{0,31}$/.test(stem)) {
      setNotice({ kind: 'error', message: zh() ? '文件名须为小写字母开头，仅含 a-z / 0-9 / _（≤32 字符）' : 'Name must match ^[a-z][a-z0-9_]{0,31}$' });
      return;
    }
    const kind = newKind();
    const tpl = kind === 'lib' ? LIB_TEMPLATE(stem) : SKILL_TEMPLATE(stem);
    setSelectedKind(kind);
    setSelectedName(stem);
    setSource(tpl);
    setSavedSource('');
    setIsNew(true);
    setCreating(false);
    setNewName('');
    setArgsJson(kind === 'script' ? '{\n  "text": "测试"\n}' : '{}');
    setRunResult(null);
    setNotice({ kind: 'info', message: zh() ? '已生成模板，可先一键试跑再保存热加载。' : 'Template ready. Test run or save to activate.' });
  }

  async function handleSave() {
    if (!selectedName() || saving()) return;
    setSaving(true);
    setNotice(null);
    try {
      const res = await saveQwenSkill(selectedKind(), selectedName(), source());
      setSavedSource(source());
      setIsNew(false);
      await refreshList(true);
      setNotice({
        kind: 'success',
        message: zh()
          ? `已保存 ${res.kind === 'lib' ? 'lib' : 'scripts'}/${res.name}.lua（${res.size} B）${res.exposed ? ' · 下次喊 Sophia 即生效' : ' · 未暴露给 AI'}`
          : `Saved ${res.name}.lua (${res.size} B)`,
      });
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setSaving(false);
    }
  }

  async function handleDelete() {
    if (!selectedName() || deleting()) return;
    if (isNew()) {
      setIsNew(false);
      setSelectedName('');
      setSource('');
      setSavedSource('');
      return;
    }
    const label = `${selectedKind() === 'lib' ? 'lib' : 'scripts'}/${selectedName()}.lua`;
    if (!window.confirm(zh() ? `确认删除 ${label}？` : `Delete ${label}?`)) return;
    setDeleting(true);
    setNotice(null);
    try {
      await deleteQwenSkill(selectedKind(), selectedName());
      setSelectedName('');
      setSource('');
      setSavedSource('');
      setRunResult(null);
      await refreshList(false);
      setNotice({ kind: 'success', message: zh() ? `已删除 ${label}` : `Deleted ${label}` });
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setDeleting(false);
    }
  }

  async function handleRun() {
    if (!selectedName() || selectedKind() !== 'script' || running()) return;
    let parsedArgs: Record<string, unknown> = {};
    const raw = argsJson().trim();
    if (raw) {
      try {
        const val = JSON.parse(raw);
        if (!val || typeof val !== 'object' || Array.isArray(val)) throw new Error('args must be a JSON object');
        parsedArgs = val as Record<string, unknown>;
      } catch (err) {
        setNotice({ kind: 'error', message: (zh() ? '试跑参数 JSON 格式错误：' : 'Invalid args JSON: ') + (err instanceof Error ? err.message : String(err)) });
        return;
      }
    }
    setRunning(true);
    setNotice(null);
    try {
      const res = await runQwenSkill(selectedName(), parsedArgs, source());
      setRunResult(res);
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setRunning(false);
    }
  }

  function toggleExposedInHeader() {
    if (selectedKind() !== 'script') return;
    const text = source();
    const match = text.match(/--\[\[@skill([\s\S]*?)\]\]/);
    if (!match) {
      setSource(
        `--[[@skill\n{\n  "desc": "${selectedName()} 技能",\n  "params": {},\n  "caps": []\n}\n]]\n\n` + text,
      );
      return;
    }
    try {
      const parsed = JSON.parse(match[1] ?? '{}');
      parsed.enabled = parsed.enabled === false ? true : false;
      const replaced = `--[[@skill\n${JSON.stringify(parsed, null, 2)}\n]]`;
      setSource(text.replace(match[0], replaced));
    } catch {
      setNotice({ kind: 'error', message: zh() ? '当前 --[[@skill]] JSON 无法解析，请先修正语法。' : 'Fix @skill JSON before toggling.' });
    }
  }

  function onEditorKeyDown(e: KeyboardEvent & { currentTarget: HTMLTextAreaElement }) {
    if (e.key === 'Tab') {
      e.preventDefault();
      const el = e.currentTarget;
      const start = el.selectionStart;
      const end = el.selectionEnd;
      const next = source().slice(0, start) + '  ' + source().slice(end);
      setSource(next);
      queueMicrotask(() => {
        el.selectionStart = el.selectionEnd = start + 2;
      });
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 's') {
      e.preventDefault();
      void handleSave();
    }
  }

  onMount(() => {
    void refreshList(false);
  });

  return (
    <div class="rh-view">
      <header class="rh-hud">
        <div class="rh-hud-left">
          <span class="rh-hud-tag">MODULE 04 // LUA SKILL STUDIO</span>
          <h1 class="rh-hud-title">{zh() ? '技能脚本工坊' : 'Lua Skill Studio'}</h1>
          <p class="rh-hud-sub">
            {zh()
              ? '1 技能 = 1 个 .lua 单文件 · 顶部 --[[@skill]] 即暴露给 AI · 免编译热更新与板端直跑'
              : 'Single-file .lua skills · --[[@skill]] header exposes to AI · hot-reload & live run'}
          </p>
        </div>
        <div class="rh-hud-telemetry">
          <div class="rh-telem-chip">
            <span>AI EXPOSED</span>
            <strong>{exposedCount()}</strong>
          </div>
          <div class="rh-telem-chip">
            <span>TOTAL FILES</span>
            <strong>{items().length}</strong>
          </div>
          <button type="button" class="qc-tool rh-btn-outline-gold" onClick={() => setShowDocs((v) => !v)}>
            {showDocs() ? (zh() ? '收起 API 速查' : 'Hide API') : zh() ? 'Lua/C++ API 速查' : 'API Reference'}
          </button>
          <button type="button" class="qc-tool" onClick={() => void refreshList(true)} disabled={loadingList()}>
            {loadingList() ? '...' : zh() ? '刷新列表' : 'Refresh'}
          </button>
        </div>
      </header>

      <div class="rh-skills-wrap">
        <Show when={!httpsReady()}>
          <Banner kind="error" message={zh() ? '技能脚本工坊仅在 HTTPS（443）下可用，请切换到 https:// 访问本设备。' : 'Skill Studio requires HTTPS.'} />
        </Show>

        <Show when={notice()}>
          {(n) => <Banner kind={n().kind} message={n().message} />}
        </Show>

        <Show when={showDocs()}>
          <section class="rh-card-cyan rh-skills-docs">
            <div class="rh-skills-docs-head">
              <strong>{zh() ? '统一 C/C++ → Lua API 速查（按 @skill.caps 声明注入）' : 'Unified Lua/C++ API Cheatsheet'}</strong>
              <span>{zh() ? `板端已启用能力：${availableCaps().join(', ') || 'led, audio, timer, kv, net, fs, gpio'}` : availableCaps().join(', ')}</span>
            </div>
            <div class="rh-skills-docs-grid">
              <For each={API_CHEATSHEET}>
                {([mod, api]) => (
                  <div class="rh-skills-doc-row">
                    <code>{mod}</code>
                    <span>{api}</span>
                  </div>
                )}
              </For>
            </div>
          </section>
        </Show>

        <div class="rh-skills-grid">
          <aside class="rh-card-gold rh-skills-rail">
            <div class="rh-skills-rail-head">
              <div class="rh-skills-filters">
                {(['all', 'exposed', 'hidden', 'lib'] as FilterKind[]).map((f) => (
                  <button
                    type="button"
                    class="rh-skills-pill"
                    classList={{ active: filter() === f }}
                    onClick={() => setFilter(f)}
                  >
                    {f === 'all'
                      ? zh() ? '全部' : 'All'
                      : f === 'exposed'
                        ? zh() ? 'AI 技能' : 'AI'
                        : f === 'hidden'
                          ? zh() ? '隐藏' : 'Hidden'
                          : 'Lib'}
                  </button>
                ))}
              </div>
              <button
                type="button"
                class="qc-tool rh-btn-outline-gold"
                onClick={() => setCreating((v) => !v)}
              >
                {zh() ? '+ 新建' : '+ New'}
              </button>
            </div>

            <Show when={creating()}>
              <div class="rh-skills-create">
                <div class="rh-skills-create-row">
                  <select
                    class="rh-skills-input"
                    value={newKind()}
                    onChange={(e) => setNewKind(e.currentTarget.value as QwenSkillKind)}
                  >
                    <option value="script">scripts/（技能或脚本）</option>
                    <option value="lib">lib/（私有库）</option>
                  </select>
                  <input
                    class="rh-skills-input"
                    placeholder={zh() ? '英文名 如 ha_light' : 'stem e.g. ha_light'}
                    value={newName()}
                    onInput={(e) => setNewName(e.currentTarget.value)}
                    onKeyDown={(e) => e.key === 'Enter' && startCreate()}
                  />
                </div>
                <div class="rh-skills-create-actions">
                  <button type="button" class="qc-tool rh-btn-outline-gold" onClick={startCreate}>
                    {zh() ? '生成单文件模板' : 'Create Template'}
                  </button>
                  <button type="button" class="qc-tool" onClick={() => setCreating(false)}>
                    {zh() ? '取消' : 'Cancel'}
                  </button>
                </div>
              </div>
            </Show>

            <div class="rh-skills-list">
              <For
                each={filteredItems()}
                fallback={
                  <div class="rh-skills-empty">
                    {loadingList() ? (zh() ? '读取板端脚本中…' : 'Loading…') : zh() ? '暂无匹配脚本' : 'No files'}
                  </div>
                }
              >
                {(item) => {
                  const active = () => !isNew() && selectedKind() === item.kind && selectedName() === item.name;
                  return (
                    <button
                      type="button"
                      class="rh-skill-row"
                      classList={{ active: active(), invalid: !!item.error }}
                      onClick={() => void openItem(item.kind, item.name, item)}
                    >
                      <div class="rh-skill-row-top">
                        <strong>{item.kind === 'lib' ? `lib/${item.name}.lua` : `${item.name}.lua`}</strong>
                        <span
                          class="rh-skill-tag"
                          classList={{
                            exposed: item.exposed,
                            lib: item.kind === 'lib',
                            err: !!item.error,
                          }}
                        >
                          {item.error
                            ? zh() ? '异常' : 'ERR'
                            : item.kind === 'lib'
                              ? 'LIB'
                              : item.exposed
                                ? 'AI'
                                : zh() ? '隐藏' : 'LOCAL'}
                        </span>
                      </div>
                      <p class="rh-skill-desc">{item.error || item.desc || (zh() ? '无 @skill 头（对 AI 不可见）' : 'No @skill header')}</p>
                      <Show when={item.caps?.length}>
                        <div class="rh-skill-caps">
                          <For each={item.caps}>{(c) => <span>{c}</span>}</For>
                        </div>
                      </Show>
                    </button>
                  );
                }}
              </For>
            </div>
          </aside>

          <section class="rh-card-cyan rh-skills-editor-pane">
            <Show
              when={selectedName()}
              fallback={
                <div class="rh-skills-placeholder">
                  <strong>{zh() ? '选择左侧 .lua 文件或点击「+ 新建」' : 'Select a .lua file or create a new one'}</strong>
                  <p>{zh() ? '在文件顶部写入 --[[@skill {...}]] 即可自动成为 Sophia 可调用的语音工具；不写头或放在 lib/ 下则严格对 AI 不可见。' : 'Add a --[[@skill {...}]] block at the top to expose as an AI tool.'}</p>
                </div>
              }
            >
              <div class="rh-skills-toolbar">
                <div class="rh-skills-filetitle">
                  <code>{`${selectedKind() === 'lib' ? 'lib' : 'scripts'}/${selectedName()}.lua`}</code>
                  <Show when={dirty()}>
                    <span class="rh-skill-dirty">{zh() ? '未保存' : 'UNSAVED'}</span>
                  </Show>
                  <span class="rh-skill-bytes">{`${sourceBytes()} / 12,288 B`}</span>
                </div>
                <div class="rh-skills-actions">
                  <Show when={selectedKind() === 'script'}>
                    <button type="button" class="qc-tool" onClick={toggleExposedInHeader}>
                      {selectedMeta()?.exposed ? (zh() ? '切换为隐藏' : 'Hide from AI') : zh() ? '暴露给 AI' : 'Expose to AI'}
                    </button>
                  </Show>
                  <button
                    type="button"
                    class="qc-tool rh-btn-outline-gold"
                    onClick={() => void handleSave()}
                    disabled={saving() || loadingSource() || sourceBytes() === 0 || sourceBytes() > 12288}
                  >
                    {saving() ? (zh() ? '保存中…' : 'Saving…') : zh() ? '保存并热加载' : 'Save & Reload'}
                  </button>
                  <button
                    type="button"
                    class="qc-tool rh-btn-danger"
                    onClick={() => void handleDelete()}
                    disabled={deleting()}
                  >
                    {zh() ? '删除' : 'Delete'}
                  </button>
                </div>
              </div>

              <textarea
                class="rh-skills-code"
                spellcheck={false}
                value={source()}
                disabled={loadingSource()}
                onInput={(e) => setSource(e.currentTarget.value)}
                onKeyDown={onEditorKeyDown}
              />

              <Show when={selectedKind() === 'script'}>
                <div class="rh-skills-runner">
                  <div class="rh-skills-runner-head">
                    <span>{zh() ? '板端直跑测试（直接运行上方编辑器内容，无需先保存）' : 'Live On-Device Test Runner (runs current editor buffer)'}</span>
                    <button
                      type="button"
                      class="qc-tool rh-btn-outline-gold"
                      onClick={() => void handleRun()}
                      disabled={running() || !source().trim()}
                    >
                      {running() ? (zh() ? '执行中…' : 'Running…') : zh() ? '▶ 一键试跑' : '▶ Run Draft'}
                    </button>
                  </div>
                  <div class="rh-skills-runner-grid">
                    <div>
                      <label class="rh-skills-sublabel">{zh() ? 'args（JSON 对象）' : 'args (JSON object)'}</label>
                      <textarea
                        class="rh-skills-args"
                        spellcheck={false}
                        value={argsJson()}
                        onInput={(e) => setArgsJson(e.currentTarget.value)}
                      />
                    </div>
                    <div class="rh-skills-output">
                      <label class="rh-skills-sublabel">
                        {zh() ? '执行回显' : 'Output'}
                        <Show when={runResult()}>
                          {(r) => (
                            <span class="rh-skills-metrics">
                              {`${r().ok ? 'OK' : 'FAIL'} · ${r().elapsed_ms} ms · ${(r().peak_bytes / 1024).toFixed(1)} KiB`}
                            </span>
                          )}
                        </Show>
                      </label>
                      <Show
                        when={runResult()}
                        fallback={<pre class="rh-skills-console muted">{zh() ? '点击「一键试跑」查看返回值与 sys.log 输出' : 'Click Run Draft to see result and logs'}</pre>}
                      >
                        {(r) => (
                          <pre class="rh-skills-console" classList={{ err: !r().ok }}>
                            {r().ok ? r().result : `ERROR: ${r().error || 'failed'}`}
                            {r().logs?.length ? '\n--- sys.log ---\n' + r().logs.join('\n') : ''}
                          </pre>
                        )}
                      </Show>
                    </div>
                  </div>
                </div>
              </Show>
            </Show>
          </section>
        </div>
      </div>
    </div>
  );
}
