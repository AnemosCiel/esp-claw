import { createEffect, createMemo, createSignal, For, Match, onCleanup, onMount, Show, Switch } from 'solid-js';
import {
  deleteQwenSkill,
  fetchQwenBytecode,
  fetchQwenCliEvents,
  fetchQwenPins,
  fetchQwenServer,
  fetchQwenSkill,
  fetchQwenSkills,
  postQwenCli,
  resetQwenPins,
  runQwenSkill,
  saveQwenServer,
  saveQwenSkill,
  type QwenBytecodeStats,
  type QwenPinInfo,
  type QwenServerConfig,
  type QwenSkillKind,
  type QwenSkillMeta,
  type QwenSkillRunResult,
} from '../../api/client';
import { Banner } from '../../components/ui/Banner';
import { currentLocale } from '../../i18n';
import { useDirtyTracker } from '../../state/dirty';

type SubTab = 'scripts' | 'cli' | 'pins' | 'server';
type FilterKind = 'all' | 'exposed' | 'hidden' | 'lib';
type TermLine = { kind: 'cmd' | 'ok' | 'err' | 'lua'; text: string };

const SKILL_TEMPLATE = (name: string) => `--[[@skill
{
  "desc": "简述该技能的用途（带 @skill 头的根目录主脚本会自动暴露给 Sophia）",
  "params": {
    "text": { "type": "string", "desc": "可选输入" }
  },
  "required": [],
  "caps": []
}
]]

sys.log("running ${name}")
return "已执行 ${name}：" .. tostring(args.text or "ok")
`;

const LIB_TEMPLATE = (name: string) => `-- 公共库 /Library/${name}.lua（预编译入 luac 分区，永不暴露给 AI）
local M = {}

function M.hello(who)
  return "hello " .. tostring(who or "s31")
end

return M
`;

const API_CHEATSHEET = [
  ['基础库', 'math, string, table, json.encode/decode, require("lib")'],
  ['pin', 'pin.list(), pin.deinit(pin), pin.reset_all()'],
  ['gpio', 'caps:["gpio"] → setup(pin,mode[,pull]), read/write/toggle, attach_irq/poll_irq/detach_irq, deinit'],
  ['pwm', 'caps:["pwm"] → setup(pin,freq[,duty,bits]), duty, freq, servo(pin,deg), deinit'],
  ['adc', 'caps:["adc"] → setup(pin[,atten]), read(pin), read_mv(pin), deinit (GPIO 42..49)'],
  ['i2c', 'caps:["i2c"] → setup(1|2,sda,scl[,hz]), scan, write/read, write_reg/read_reg, deinit'],
  ['spi', 'caps:["spi"] → setup(2|3,{sck,mosi,miso,cs,freq_hz,mode}), transfer/write/read, deinit'],
  ['uart', 'caps:["uart"] → setup(1..3,{tx,rx,baud}), write/read/available/flush, deinit'],
  ['rmt', 'caps:["rmt"] → setup_tx(pin[,hz]), write_pulses, ws2812(pin,rgbs), deinit'],
  ['pcnt', 'caps:["pcnt"] → setup(unit,a[,b]), read, clear, deinit'],
  ['can', 'caps:["can"] → setup(0|1,{tx,rx,bitrate}), send(bus,id,data[,ext]), recv, deinit'],
  ['cli', '默认开放 → cli.recv([ms]), cli.poll(), cli.reply(id,text), cli.send(text)'],
  ['sys/kv/fs', 'sys.*, kv.get/set/del, fs.read/write/delete/list (DATA/user/)'],
  ['led/audio/net', 'led.*, audio.*, timer.*, net.http(m,url,opts), net.weather([city])'],
];

const QUICK_CMDS = [
  'cli help',
  'cli ls',
  'cli bc',
  'cli pins',
  'cli lanes',
  'sys info',
  'sys eth',
  'lua demo ping',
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

  const [tab, setTab] = createSignal<SubTab>('scripts');
  const [items, setItems] = createSignal<QwenSkillMeta[]>([]);
  const [availableCaps, setAvailableCaps] = createSignal<string[]>([]);
  const [bcStats, setBcStats] = createSignal<QwenBytecodeStats | null>(null);
  const [filter, setFilter] = createSignal<FilterKind>('all');
  const [loadingList, setLoadingList] = createSignal(false);
  const [loadingSource, setLoadingSource] = createSignal(false);

  const [selectedKind, setSelectedKind] = createSignal<QwenSkillKind>('root');
  const [selectedName, setSelectedName] = createSignal('');
  const [isNew, setIsNew] = createSignal(false);
  const [source, setSource] = createSignal('');
  const [savedSource, setSavedSource] = createSignal('');

  const [creating, setCreating] = createSignal(false);
  const [newKind, setNewKind] = createSignal<QwenSkillKind>('root');
  const [newName, setNewName] = createSignal('');

  const [argsJson, setArgsJson] = createSignal('{}');
  const [saving, setSaving] = createSignal(false);
  const [deleting, setDeleting] = createSignal(false);
  const [running, setRunning] = createSignal(false);
  const [runResult, setRunResult] = createSignal<QwenSkillRunResult | null>(null);
  const [showDocs, setShowDocs] = createSignal(false);
  const [notice, setNotice] = createSignal<{ kind: 'success' | 'error' | 'info'; message: string } | null>(null);

  // CLI Terminal state
  const [cliInput, setCliInput] = createSignal('');
  const [cliHistory, setCliHistory] = createSignal<string[]>([]);
  const [histIdx, setHistIdx] = createSignal(-1);
  const [termLines, setTermLines] = createSignal<TermLine[]>([]);
  const [cliBusy, setCliBusy] = createSignal(false);
  const [wsLive, setWsLive] = createSignal(false);
  let ws: WebSocket | null = null;
  let lastEventSeq = 0;

  // Pins state
  const [pins, setPins] = createSignal<QwenPinInfo[]>([]);
  const [loadingPins, setLoadingPins] = createSignal(false);

  // Remote Server state
  const [serverCfg, setServerCfg] = createSignal<QwenServerConfig>({ enabled: false, url: '', token: '', connected: false });
  const [srvTokenDraft, setSrvTokenDraft] = createSignal('');
  const [srvClearToken, setSrvClearToken] = createSignal(false);
  const [savingSrv, setSavingSrv] = createSignal(false);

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
      if (f === 'exposed') return it.kind === 'root' && it.exposed;
      if (f === 'hidden') return it.kind === 'root' && !it.exposed;
      if (f === 'lib') return it.kind === 'lib';
      return true;
    });
  });

  const sourceBytes = createMemo(() => new TextEncoder().encode(source()).length);

  function appendTerm(kind: TermLine['kind'], text: string) {
    setTermLines((prev) => [...prev.slice(-120), { kind, text }]);
  }

  async function refreshList(keepSelection = true) {
    if (!httpsReady()) return;
    setLoadingList(true);
    try {
      const [res, bc] = await Promise.all([
        fetchQwenSkills(),
        fetchQwenBytecode().catch(() => null),
      ]);
      setItems(res.items || []);
      setAvailableCaps(res.caps || []);
      if (bc) setBcStats(bc);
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
      setNotice({ kind: 'error', message: zh() ? '文件名须为小写字母开头，仅含 a-z / 0-9 / _（≤32 字符）' : 'Invalid filename stem' });
      return;
    }
    const kind = newKind();
    setSelectedKind(kind);
    setSelectedName(stem);
    setSource(kind === 'lib' ? LIB_TEMPLATE(stem) : SKILL_TEMPLATE(stem));
    setSavedSource('');
    setIsNew(true);
    setCreating(false);
    setNewName('');
    setArgsJson(kind === 'root' ? '{\n  "text": "test"\n}' : '{}');
    setRunResult(null);
    setNotice({ kind: 'info', message: zh() ? '模板已就绪，保存后将自动编译为 Lua 5.4 字节码写入 luac 分区。' : 'Template ready.' });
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
      const path = res.kind === 'lib' ? `/Library/${res.name}.lua` : `/${res.name}.lua`;
      const bc = res.bytecode_ok ? ` · LUAC ${res.bytecode_bytes ?? 0} B` : ' · SRC';
      setNotice({
        kind: 'success',
        message: zh()
          ? `已保存 ${path}（${res.size} B${bc}）${res.exposed ? ' · AI 已热加载' : ''}`
          : `Saved ${path} (${res.size} B${bc})`,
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
    const label = selectedKind() === 'lib' ? `/Library/${selectedName()}.lua` : `/${selectedName()}.lua`;
    if (!window.confirm(zh() ? `确认删除 ${label} 及对应 luac 字节码？` : `Delete ${label}?`)) return;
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
    if (!selectedName() || selectedKind() !== 'root' || running()) return;
    let parsedArgs: Record<string, unknown> = {};
    const raw = argsJson().trim();
    if (raw) {
      try {
        const val = JSON.parse(raw);
        if (!val || typeof val !== 'object' || Array.isArray(val)) throw new Error('args must be a JSON object');
        parsedArgs = val as Record<string, unknown>;
      } catch (err) {
        setNotice({ kind: 'error', message: (zh() ? '试跑参数 JSON 错误：' : 'Invalid args JSON: ') + (err instanceof Error ? err.message : String(err)) });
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
    if (selectedKind() !== 'root') return;
    const text = source();
    const match = text.match(/--\[\[@skill([\s\S]*?)\]\]/);
    if (!match) {
      setSource(`--[[@skill\n{\n  "desc": "${selectedName()} 技能",\n  "params": {},\n  "caps": []\n}\n]]\n\n` + text);
      return;
    }
    try {
      const parsed = JSON.parse(match[1] ?? '{}');
      parsed.enabled = parsed.enabled === false ? true : false;
      setSource(text.replace(match[0], `--[[@skill\n${JSON.stringify(parsed, null, 2)}\n]]`));
    } catch {
      setNotice({ kind: 'error', message: zh() ? '当前 --[[@skill]] JSON 无法解析，请先修正语法。' : 'Fix @skill JSON first.' });
    }
  }

  function onEditorKeyDown(e: KeyboardEvent & { currentTarget: HTMLTextAreaElement }) {
    if (e.key === 'Tab') {
      e.preventDefault();
      const el = e.currentTarget;
      const start = el.selectionStart;
      const end = el.selectionEnd;
      setSource(source().slice(0, start) + '  ' + source().slice(end));
      queueMicrotask(() => {
        el.selectionStart = el.selectionEnd = start + 2;
      });
    } else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 's') {
      e.preventDefault();
      void handleSave();
    }
  }

  // CLI WebSocket & HTTPS fallback
  function connectWs() {
    if (!httpsReady() || ws) return;
    try {
      const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
      const sock = new WebSocket(`${proto}//${window.location.host}/ws/cli`);
      ws = sock;
      sock.onopen = () => setWsLive(true);
      sock.onclose = () => {
        if (ws === sock) ws = null;
        setWsLive(false);
      };
      sock.onerror = () => setWsLive(false);
      sock.onmessage = (ev) => {
        const text = String(ev.data ?? '');
        try {
          const obj = JSON.parse(text);
          if (obj.from === 'lua') {
            appendTerm('lua', `[lua${obj.id ? ' #' + obj.id : ''}] ${obj.reply ?? obj.text ?? text}`);
          } else if (obj.ok === false) {
            appendTerm('err', `ERR: ${obj.error || text}`);
          } else if (obj.queued) {
            appendTerm('ok', `queued -> claw_msgq (id=${obj.id})`);
          } else {
            appendTerm('ok', obj.output ?? text);
          }
        } catch {
          appendTerm('ok', text);
        }
      };
    } catch {
      setWsLive(false);
    }
  }

  async function sendCli(raw?: string) {
    const cmd = (raw ?? cliInput()).trim();
    if (!cmd || cliBusy()) return;
    setCliInput('');
    setCliHistory((h) => [cmd, ...h.filter((x) => x !== cmd)].slice(0, 30));
    setHistIdx(-1);
    appendTerm('cmd', `> ${cmd}`);
    if (ws && ws.readyState === WebSocket.OPEN) {
      ws.send(cmd);
      return;
    }
    setCliBusy(true);
    try {
      const res = await postQwenCli(cmd);
      if (!res.ok) appendTerm('err', `ERR: ${res.error || 'failed'}`);
      else if (res.queued) appendTerm('ok', `queued -> claw_msgq (id=${res.id})`);
      else appendTerm('ok', res.output ?? JSON.stringify(res));
    } catch (err) {
      appendTerm('err', err instanceof Error ? err.message : String(err));
    } finally {
      setCliBusy(false);
    }
  }

  function onCliKeyDown(e: KeyboardEvent) {
    if (e.key === 'Enter') {
      e.preventDefault();
      void sendCli();
    } else if (e.key === 'ArrowUp') {
      const h = cliHistory();
      if (!h.length) return;
      e.preventDefault();
      const next = Math.min(histIdx() + 1, h.length - 1);
      setHistIdx(next);
      setCliInput(h[next] ?? '');
    } else if (e.key === 'ArrowDown') {
      const h = cliHistory();
      if (!h.length) return;
      e.preventDefault();
      const next = histIdx() - 1;
      setHistIdx(next);
      setCliInput(next < 0 ? '' : h[next] ?? '');
    }
  }

  async function refreshPins() {
    if (!httpsReady()) return;
    setLoadingPins(true);
    try {
      const res = await fetchQwenPins();
      setPins(res.pins || []);
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setLoadingPins(false);
    }
  }

  async function handleResetPins() {
    if (!window.confirm(zh() ? '确认释放全部 Lua 占用的 J2 引脚并恢复默认高阻态？' : 'Reset all Lua-owned J2 pins?')) return;
    try {
      await resetQwenPins();
      await refreshPins();
      setNotice({ kind: 'success', message: zh() ? '全部 Lua 占用引脚已反初始化并恢复默认高阻态。' : 'All Lua pins reset.' });
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    }
  }

  async function refreshServer() {
    if (!httpsReady()) return;
    try {
      const cfg = await fetchQwenServer();
      setServerCfg(cfg);
      setSrvTokenDraft('');
      setSrvClearToken(false);
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    }
  }

  async function handleSaveServer() {
    if (savingSrv()) return;
    setSavingSrv(true);
    setNotice(null);
    try {
      const cur = serverCfg();
      const res = await saveQwenServer({
        enabled: cur.enabled,
        url: cur.url.trim(),
        token: srvClearToken() ? '' : srvTokenDraft().trim(),
        clear_token: srvClearToken(),
      });
      setServerCfg(res);
      setSrvTokenDraft('');
      setSrvClearToken(false);
      setNotice({ kind: 'success', message: zh() ? '远端 CLI 服务器配置已保存至 NVS。' : 'Remote CLI server saved.' });
    } catch (err) {
      setNotice({ kind: 'error', message: err instanceof Error ? err.message : String(err) });
    } finally {
      setSavingSrv(false);
    }
  }

  createEffect(() => {
    const t = tab();
    if (t === 'pins') void refreshPins();
    else if (t === 'server') void refreshServer();
    else if (t === 'cli') connectWs();
  });

  onMount(() => {
    void refreshList(false);
    const poll = window.setInterval(async () => {
      if (tab() !== 'cli' || wsLive() || !httpsReady()) return;
      try {
        const ev = await fetchQwenCliEvents(lastEventSeq);
        if (ev.seq > lastEventSeq) {
          lastEventSeq = ev.seq;
          for (const e of ev.events || []) {
            appendTerm('lua', `[lua${e.id ? ' #' + e.id : ''}] ${e.reply ?? e.text ?? JSON.stringify(e)}`);
          }
        }
      } catch {
        /* ignore transient poll failure */
      }
    }, 2000);
    onCleanup(() => {
      window.clearInterval(poll);
      ws?.close();
      ws = null;
    });
  });

  return (
    <div class="rh-view">
      <header class="rh-hud">
        <div class="rh-hud-left">
          <span class="rh-hud-tag">MODULE 04 // LUA + HARDWARE + 5-CH CLI</span>
          <h1 class="rh-hud-title">{zh() ? '脚本 · 引脚 · CLI 控制台' : 'Lua · Pins · CLI Studio'}</h1>
          <p class="rh-hud-sub">
            {zh()
              ? '根目录主脚本 / Library 库 · 独立 luac 字节码分区 · J2 25 脚全开放 · 5 通道 CLI & Lua 消息队列'
              : 'Root & Library Lua · Dedicated luac partition · 25 J2 pins · 5-ch CLI & msgq'}
          </p>
        </div>
        <div class="rh-hud-telemetry">
          <div class="rh-telem-chip">
            <span>AI SKILLS</span>
            <strong>{exposedCount()}</strong>
          </div>
          <div class="rh-telem-chip">
            <span>LUAC CACHE</span>
            <strong>
              {bcStats()
                ? bcStats()!.available
                  ? `${bcStats()!.slots_used}/${bcStats()!.slots_total}`
                  : 'SRC'
                : '—'}
            </strong>
          </div>
          <button type="button" class="qc-tool rh-btn-outline-gold" onClick={() => setShowDocs((v) => !v)}>
            {showDocs() ? (zh() ? '收起 API' : 'Hide API') : zh() ? '硬件 API 速查' : 'HW API Ref'}
          </button>
        </div>
      </header>

      <div class="rh-skills-wrap">
        <Show when={!httpsReady()}>
          <Banner kind="error" message={zh() ? '本控制台仅在 HTTPS（443）下可用，请切换到 https:// 访问本设备。' : 'Requires HTTPS.'} />
        </Show>

        <Show when={notice()}>
          {(n) => <Banner kind={n().kind} message={n().message} />}
        </Show>

        <div class="rh-skills-subtabs">
          {([
            ['scripts', zh() ? '01 // 脚本与字节码' : '01 // Scripts & LUAC'],
            ['cli', zh() ? '02 // 实时 CLI 终端' : '02 // Live CLI'],
            ['pins', zh() ? '03 // J2 引脚地图' : '03 // J2 Pin Map'],
            ['server', zh() ? '04 // 远端服务器' : '04 // Remote Server'],
          ] as [SubTab, string][]).map(([id, label]) => (
            <button
              type="button"
              class="rh-skills-subtab"
              classList={{ active: tab() === id }}
              onClick={() => setTab(id)}
            >
              {label}
            </button>
          ))}
        </div>

        <Show when={showDocs()}>
          <section class="rh-card-cyan rh-skills-docs">
            <div class="rh-skills-docs-head">
              <strong>{zh() ? 'Arduino / 树莓派风格 Lua 硬件 & 系统 API 速查' : 'Arduino/RPi-style Lua Hardware API'}</strong>
              <span>{availableCaps().join(', ')}</span>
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

        <Switch>
          <Match when={tab() === 'scripts'}>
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
                        {f === 'all' ? (zh() ? '全部' : 'All') : f === 'exposed' ? 'AI' : f === 'hidden' ? (zh() ? '主脚本' : 'Root') : 'Library'}
                      </button>
                    ))}
                  </div>
                  <button type="button" class="qc-tool rh-btn-outline-gold" onClick={() => setCreating((v) => !v)}>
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
                        <option value="root">/（根目录主脚本 · 可含 @skill）</option>
                        <option value="lib">/Library/（公共库 · 不暴露 AI）</option>
                      </select>
                      <input
                        class="rh-skills-input"
                        placeholder={zh() ? '英文名 如 servo_ctrl' : 'stem e.g. servo_ctrl'}
                        value={newName()}
                        onInput={(e) => setNewName(e.currentTarget.value)}
                        onKeyDown={(e) => e.key === 'Enter' && startCreate()}
                      />
                    </div>
                    <div class="rh-skills-create-actions">
                      <button type="button" class="qc-tool rh-btn-outline-gold" onClick={startCreate}>
                        {zh() ? '生成模板' : 'Create'}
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
                    fallback={<div class="rh-skills-empty">{loadingList() ? '加载中…' : '暂无脚本'}</div>}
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
                            <strong>{item.kind === 'lib' ? `Library/${item.name}.lua` : `/${item.name}.lua`}</strong>
                            <div class="rh-skill-badges">
                              <Show when={item.bytecode_ok}>
                                <span class="rh-skill-tag luac">{`BC ${item.bytecode_bytes ?? 0}B`}</span>
                              </Show>
                              <span
                                class="rh-skill-tag"
                                classList={{ exposed: item.exposed, lib: item.kind === 'lib', err: !!item.error }}
                              >
                                {item.error ? 'ERR' : item.kind === 'lib' ? 'LIB' : item.exposed ? 'AI' : 'ROOT'}
                              </span>
                            </div>
                          </div>
                          <p class="rh-skill-desc">{item.error || item.desc || (zh() ? '普通主脚本（不暴露给 AI）' : 'Local script')}</p>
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
                      <strong>{zh() ? '选择左侧 .lua 文件或点击「+ 新建」' : 'Select or create a .lua file'}</strong>
                      <p>{zh() ? '根目录主脚本与 Library 库保存时均会由 Lua 解析器编译为二进制字节码写入独立 luac 分区。' : 'All root scripts and Library modules compile into the dedicated luac partition.'}</p>
                    </div>
                  }
                >
                  <div class="rh-skills-toolbar">
                    <div class="rh-skills-filetitle">
                      <code>{selectedKind() === 'lib' ? `/Library/${selectedName()}.lua` : `/${selectedName()}.lua`}</code>
                      <Show when={dirty()}>
                        <span class="rh-skill-dirty">{zh() ? '未保存' : 'UNSAVED'}</span>
                      </Show>
                      <span class="rh-skill-bytes">{`${sourceBytes()} / 12,288 B`}</span>
                    </div>
                    <div class="rh-skills-actions">
                      <Show when={selectedKind() === 'root'}>
                        <button type="button" class="qc-tool" onClick={toggleExposedInHeader}>
                          {selectedMeta()?.exposed ? (zh() ? '设为不暴露 AI' : 'Hide AI') : zh() ? '暴露给 AI' : 'Expose AI'}
                        </button>
                      </Show>
                      <button
                        type="button"
                        class="qc-tool rh-btn-outline-gold"
                        onClick={() => void handleSave()}
                        disabled={saving() || loadingSource() || sourceBytes() === 0 || sourceBytes() > 12288}
                      >
                        {saving() ? '编译保存中…' : zh() ? '保存并编译字节码' : 'Save & Compile'}
                      </button>
                      <button type="button" class="qc-tool rh-btn-danger" onClick={() => void handleDelete()} disabled={deleting()}>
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

                  <Show when={selectedKind() === 'root'}>
                    <div class="rh-skills-runner">
                      <div class="rh-skills-runner-head">
                        <span>{zh() ? '板端直跑测试（直接执行当前草稿）' : 'Live On-Device Test Runner'}</span>
                        <button
                          type="button"
                          class="qc-tool rh-btn-outline-gold"
                          onClick={() => void handleRun()}
                          disabled={running() || !source().trim()}
                        >
                          {running() ? '执行中…' : zh() ? '▶ 一键试跑' : '▶ Run Draft'}
                        </button>
                      </div>
                      <div class="rh-skills-runner-grid">
                        <div>
                          <label class="rh-skills-sublabel">args (JSON)</label>
                          <textarea class="rh-skills-args" spellcheck={false} value={argsJson()} onInput={(e) => setArgsJson(e.currentTarget.value)} />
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
                            fallback={<pre class="rh-skills-console muted">{zh() ? '点击「一键试跑」查看返回值与 sys.log' : 'Run to view output'}</pre>}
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
          </Match>

          <Match when={tab() === 'cli'}>
            <section class="rh-card-cyan rh-cli-pane">
              <div class="rh-skills-toolbar">
                <div class="rh-skills-filetitle">
                  <strong>{zh() ? '统一 5 通道 CLI 终端（C 控制指令 + Lua 消息队列）' : 'Unified CLI Terminal'}</strong>
                  <span class="rh-skill-tag" classList={{ exposed: wsLive() }}>
                    {wsLive() ? 'WSS /ws/cli LIVE' : 'HTTPS POLL'}
                  </span>
                </div>
                <button type="button" class="qc-tool" onClick={() => setTermLines([])}>
                  {zh() ? '清屏' : 'Clear'}
                </button>
              </div>
              <div class="rh-cli-chips">
                <For each={QUICK_CMDS}>
                  {(c) => (
                    <button type="button" class="rh-skills-pill" onClick={() => void sendCli(c)}>
                      {c}
                    </button>
                  )}
                </For>
              </div>
              <div class="rh-cli-screen">
                <For
                  each={termLines()}
                  fallback={<div class="rh-skills-empty">{zh() ? '输入 `cli ...` / `sys ...` 发给 C，输入 `lua <topic> <payload>` 投入 Lua 消息队列' : 'Type cli/sys or lua commands'}</div>}
                >
                  {(line) => <pre class={`rh-cli-line ${line.kind}`}>{line.text}</pre>}
                </For>
              </div>
              <div class="rh-cli-input-row">
                <input
                  class="rh-skills-input"
                  placeholder={zh() ? '输入命令：cli ls / cli pins / sys eth / lua motor speed=80' : 'cli ls | sys info | lua topic payload'}
                  value={cliInput()}
                  onInput={(e) => setCliInput(e.currentTarget.value)}
                  onKeyDown={onCliKeyDown}
                />
                <button type="button" class="qc-tool rh-btn-outline-gold" onClick={() => void sendCli()} disabled={cliBusy()}>
                  {zh() ? '发送' : 'Send'}
                </button>
              </div>
            </section>
          </Match>

          <Match when={tab() === 'pins'}>
            <section class="rh-card-gold rh-pins-pane">
              <div class="rh-skills-toolbar">
                <div class="rh-skills-filetitle">
                  <strong>{zh() ? 'CoreBoard-1 侧边 J2 25 脚 + BOOT 实时归属' : 'CoreBoard-1 J2 Live Pin Map'}</strong>
                  <span class="rh-skill-bytes">{zh() ? '音频 50~57 / RGB 60 / UART0 58~59 / 网口 5~19 硬锁保护' : 'Audio/RGB/UART0/EMAC locked'}</span>
                </div>
                <div class="rh-skills-actions">
                  <button type="button" class="qc-tool" onClick={() => void refreshPins()} disabled={loadingPins()}>
                    {zh() ? '刷新引脚' : 'Refresh'}
                  </button>
                  <button type="button" class="qc-tool rh-btn-danger" onClick={() => void handleResetPins()}>
                    {zh() ? '全部反初始化复位' : 'Reset All Pins'}
                  </button>
                </div>
              </div>
              <div class="rh-pins-grid">
                <For each={pins()} fallback={<div class="rh-skills-empty">{loadingPins() ? '读取中…' : '暂无引脚数据'}</div>}>
                  {(p) => {
                    const busy = () => !!p.owner && p.owner !== 'free' && p.owner !== 'none';
                    return (
                      <div class="rh-pin-card" classList={{ busy: busy(), ro: !!p.readonly }}>
                        <div class="rh-pin-top">
                          <strong>{`GPIO ${p.pin}`}</strong>
                          <span class="rh-skill-tag" classList={{ exposed: busy(), lib: !!p.readonly }}>
                            {p.readonly ? 'BOOT RO' : p.owner.toUpperCase()}
                          </span>
                        </div>
                        <div class="rh-pin-meta">
                          <span>{p.mode || 'default'}</span>
                          <Show when={p.adc_ch >= 0}>
                            <code>{`ADC1_CH${p.adc_ch}`}</code>
                          </Show>
                        </div>
                        <Show when={p.script}>
                          <div class="rh-pin-script">{`${p.script}${p.lane >= 0 ? ` (L${p.lane + 1})` : ''}`}</div>
                        </Show>
                      </div>
                    );
                  }}
                </For>
              </div>
            </section>
          </Match>

          <Match when={tab() === 'server'}>
            <section class="rh-card-cyan rh-srv-pane">
              <div class="rh-skills-toolbar">
                <strong>{zh() ? '远端 CLI 服务器长连配置（WebSocket ws:// / wss://）' : 'Remote CLI Server Link'}</strong>
                <span class="rh-skill-tag" classList={{ exposed: !!serverCfg().connected }}>
                  {serverCfg().connected ? (zh() ? '已连接' : 'CONNECTED') : zh() ? '未连接' : 'OFFLINE'}
                </span>
              </div>
              <label class="rh-srv-check">
                <input
                  type="checkbox"
                  checked={serverCfg().enabled}
                  onChange={(e) => setServerCfg((s) => ({ ...s, enabled: e.currentTarget.checked }))}
                />
                <span>{zh() ? '启用后台自动连接远端 CLI 服务器（Wi-Fi / RJ45 任一在线即重连）' : 'Enable auto-connect to remote CLI server'}</span>
              </label>
              <div class="rh-srv-field">
                <label class="rh-skills-sublabel">WebSocket URL (ws:// 或 wss://)</label>
                <input
                  class="rh-skills-input"
                  placeholder="wss://cli.example.com/device"
                  value={serverCfg().url}
                  onInput={(e) => setServerCfg((s) => ({ ...s, url: e.currentTarget.value }))}
                />
              </div>
              <div class="rh-srv-field">
                <label class="rh-skills-sublabel">
                  {zh() ? `Bearer Token（当前：${serverCfg().token ? '已配置 ****' : '未设置'}，留空保持原值）` : 'Bearer Token (leave blank to keep)'}
                </label>
                <input
                  type="password"
                  class="rh-skills-input"
                  placeholder={serverCfg().token ? '••••••（留空保留）' : '可选鉴权 Token'}
                  value={srvTokenDraft()}
                  disabled={srvClearToken()}
                  onInput={(e) => setSrvTokenDraft(e.currentTarget.value)}
                />
              </div>
              <label class="rh-srv-check">
                <input type="checkbox" checked={srvClearToken()} onChange={(e) => setSrvClearToken(e.currentTarget.checked)} />
                <span>{zh() ? '保存时清除已保存的 Token' : 'Clear saved token'}</span>
              </label>
              <div>
                <button type="button" class="qc-tool rh-btn-outline-gold" onClick={() => void handleSaveServer()} disabled={savingSrv()}>
                  {savingSrv() ? '保存中…' : zh() ? '保存远端服务器配置' : 'Save Server Config'}
                </button>
              </div>
            </section>
          </Match>
        </Switch>
      </div>
    </div>
  );
}
