/* Comprehensive verification of the S31 Rhodes Island 3-Console realtime bundle. */
const { JSDOM } = require('jsdom');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { gunzipSync } = require('node:zlib');
const { SourceTextModule } = require('node:vm');
const { setTimeout: sleep } = require('node:timers/promises');
const assert = require('node:assert/strict');

const html = gunzipSync(readFileSync(join(__dirname, '../dist-realtime/index.html.gz'))).toString();
const endpoint = '/api/qwen-realtime';
const volumePath = '/api/qwen/volume';
const probePath = '/api/qwen/test-connection';
const profilePath = '/api/qwen/profile';
const wifiPath = '/api/qwen-wifi';
const scanPath = '/api/qwen-wifi/scan';
const omni38 = 'qwen3.8-omni-flash-realtime';

let checks = 0;
function check(condition, message) {
  assert(condition, message);
  checks++;
}

async function until(predicate, message) {
  const deadline = Date.now() + 4000;
  while (!predicate()) {
    if (Date.now() > deadline) throw new Error(message);
    await sleep(10);
  }
}

async function testApiGuard() {
  const ts = require('typescript');
  const source = readFileSync(join(__dirname, '../src/api/client.ts'), 'utf8');
  const code = ts.transpileModule(source, {
    compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext },
  }).outputText;
  const dom = new JSDOM('', { url: 'http://esp-claw.local/', runScripts: 'outside-only' });
  try {
    let calls = 0;
    dom.window.fetch = () => {
      calls++;
    };
    const mod = new SourceTextModule(code, {
      context: dom.getInternalVMContext(),
      initializeImportMeta(meta) {
        meta.env = { MODE: 'realtime' };
      },
    });
    await mod.link(() => {});
    await mod.evaluate();
    assert.throws(() => mod.namespace.fetchQwenSettings(), /HTTPS/);
    assert.throws(() => mod.namespace.testQwenConnection(undefined, { api_key: 'test-only' }), /HTTPS/);
    assert.throws(() => mod.namespace.saveQwenSettings({ api_key: 'test-only' }, false), /HTTPS/);
    assert.throws(() => mod.namespace.saveQwenWifi({ wifi_ssid: 'x', wifi_password: 'test-only' }), /HTTPS/);
    assert.throws(() => mod.namespace.scanQwenWifi(), /HTTPS/);
    assert.throws(() => mod.namespace.postQwenProfile({ op: 'read' }), /HTTPS/);
    assert.throws(() => mod.namespace.requestVolume(undefined), /HTTPS/);
    assert.throws(() => mod.namespace.requestVolume(undefined, { level: 40 }), /HTTPS/);
    check(calls === 0, 'API guard blocks all Qwen/Wi-Fi/volume/profile calls over HTTP');
  } finally {
    dom.window.close();
  }
}

async function mountApp(opts = {}) {
  const {
    secure = true,
    hash = '',
    lang = 'zh-cn',
    statusOverrides = {},
    settingsOverrides = {},
    handlers = {},
  } = opts;
  const baseUrl = secure
    ? `https://esp-claw.local/?lang=${lang}${hash}`
    : `http://esp-claw.local:8080/?lang=${lang}${hash}`;
  const dom = new JSDOM(html, {
    url: baseUrl,
    runScripts: 'outside-only',
    pretendToBeVisual: true,
  });
  const w = dom.window;
  const d = w.document;
  w.HTMLDialogElement.prototype.showModal = function () {
    this.open = true;
  };
  w.HTMLDialogElement.prototype.close = function () {
    this.open = false;
  };
  Object.assign(w, {
    Response,
    Request,
    Headers,
    TextEncoder,
    TextDecoder,
    AbortController,
    AbortSignal,
    structuredClone,
  });

  const status = {
    boot_id: 'boot-1',
    wifi_connected: true,
    ip: '192.168.1.6',
    ap_active: true,
    ap_ssid: 'esp-claw-D2E10E',
    ap_ip: '192.168.4.1',
    wifi_mode: 'apsta',
    storage_base_path: '/data',
    qwen_state: 'sleeping',
    qwen_reason: 'Say Sophia to start',
    qwen_https: true,
    qwen_model: omni38,
    qwen_wifi_modes: true,
    memory: {
      internal: { total: 409600, free: 153600, min_free: 102400, largest: 122880 },
      psram: { total: 16777216, free: 12582912, min_free: 10485760, largest: 8388608 },
    },
    ...statusOverrides,
  };

  let settings = {
    enabled: true,
    api_key: 'sk-****',
    recovery_required: false,
    ws_url: `wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=${omni38}`,
    model: omni38,
    voice: 'Momo',
    custom_voice: '',
    default_city: '',
    vad_mode: 'semantic_vad',
    idle_seconds: 15,
    running_voice: 'Momo',
    running_custom_voice: '',
    running_default_city: '',
    running_vad_mode: 'semantic_vad',
    running_idle_seconds: 15,
    restart_required: false,
    wake_pending: false,
    persona_pending: false,
    diagnostics: {
      wake_state: 3,
      last_issue: 0,
      local_interrupts: 1,
      wake_cue_ms: 48,
      max_reply_ms: 310,
      max_buffer_ms: 140,
      max_stop_ms: 5,
      output_hz: 24000,
      connections: 2,
      vad_interrupts: 0,
      max_gap_ms: 210,
      dropped_frames: 0,
      stalls: 0,
      stall_ms: 0,
      worst_stall_ms: 0,
      overflows: 0,
    },
    ...settingsOverrides,
  };

  const requests = [];
  const posts = [];
  const wifiPosts = [];
  const probes = [];
  const scans = [];

  w.fetch = async (resource, init = {}) => {
    const target = new URL(resource, w.location.href);
    const url = target.pathname;
    requests.push({ target, method: init.method || 'GET', init });
    if (url === '/api/status') return Response.json(status);
    if (url === '/api/restart') return Response.json({ ok: true });
    if (url === volumePath) {
      check(secure && target.origin === w.location.origin && init.cache === 'no-store' && init.redirect === 'error',
        'Volume stays on device HTTPS origin');
      if (handlers.volume) return handlers.volume(init);
      return Response.json({ level: 90, muted: false, saved: true });
    }
    if (url === probePath) {
      check(secure && init.method === 'POST' && init.cache === 'no-store' && init.redirect === 'error' && init.signal,
        'Connection probe stays on device HTTPS origin with AbortSignal');
      const obj = JSON.parse(init.body);
      probes.push({ obj, init });
      if (handlers.probe) return handlers.probe(init, obj);
      return Response.json({ result: 'ok' });
    }
    if (url === scanPath) {
      scans.push(init);
      if (handlers.scan) return handlers.scan(init);
      return Response.json({ networks: [] });
    }
    if (url === wifiPath) {
      const obj = JSON.parse(init.body);
      wifiPosts.push({ obj, init });
      if (handlers.wifi) return handlers.wifi(obj, init);
      return Response.json({ ok: true });
    }
    if (url === profilePath) {
      const obj = JSON.parse(init.body);
      if (handlers.profile) return handlers.profile(obj, init);
      return Response.json({
        slot: 1,
        active: 1,
        revision: '0',
        soul: '',
        relation: '',
        care: '',
        memory1: '',
        memory2: '',
        memory3: '',
        memory4: '',
        memory5: '',
        memory6: '',
        memory7: '',
        memory8: '',
        memory9: '',
        memory10: '',
        styles: { Momo: '', Cici: '', Tina: '' },
      });
    }
    if (url === endpoint) {
      if (init.method === 'POST') {
        const obj = JSON.parse(init.body);
        posts.push({ obj, init });
        if (handlers.saveSettings) return handlers.saveSettings(obj, init);
        const { clear_api_key, ...rest } = obj;
        settings = {
          ...settings,
          ...rest,
          ws_url: obj.ws_url.split('?')[0] + '?model=' + obj.model,
          api_key: clear_api_key ? '' : obj.api_key ? 'sk-****' : settings.api_key,
          recovery_required: false,
          restart_required: !!(obj.api_key || clear_api_key || !obj.enabled || obj.ws_url !== settings.ws_url),
          wake_pending:
            obj.voice !== settings.running_voice ||
            obj.custom_voice !== settings.running_custom_voice ||
            obj.default_city !== settings.running_default_city,
        };
      } else if (handlers.getSettings) {
        return handlers.getSettings(init);
      }
      return Response.json(settings);
    }
    return new Response('Not found', { status: 404 });
  };

  const mod = new SourceTextModule(d.querySelector('script').textContent, {
    context: dom.getInternalVMContext(),
    initializeImportMeta: (meta) => {
      meta.url = w.location.href;
    },
  });
  await mod.link(() => {});
  await mod.evaluate();

  const input = (el, val) => {
    el.value = val;
    el.dispatchEvent(new w.Event('input', { bubbles: true }));
  };
  const field = (label) =>
    d.getElementById(
      [...d.querySelectorAll('label')].find((el) => el.textContent.startsWith(label)).htmlFor,
    );
  const button = (label) => [...d.querySelectorAll('button')].find((el) => el.textContent.includes(label));

  return { dom, w, d, status, getSettings: () => settings, setSettings: (s) => (settings = s), requests, posts, wifiPosts, probes, scans, input, field, button };
}

async function runTests() {
  // 1. Static bundle security & WakeNet 10 Sophia invariants
  check(html.includes('“Sophia”') && html.includes('· Sophia') && !html.includes('千问大小姐') && !html.includes('大小姐'),
    'Dedicated bundle uses WakeNet 10 Sophia wake word consistently');
  for (const retired of ['Serena', 'xuxiaoqiao_v3.1', 'Cherry', 'Chelsie']) {
    check(!html.includes(retired), 'No retired legacy voice label in dedicated bundle: ' + retired);
  }
  const models = [...new Set(html.match(/qwen[a-z0-9._-]*-(?:omni|audio)(?:-[a-z0-9._]+)*-realtime(?:-[a-z0-9._]+)*/gi) || [])];
  assert.deepEqual(models, [omni38], 'Dedicated bundle references only qwen3.8-omni-flash-realtime');
  checks++;
  check(html.includes('#persona') && html.includes(profilePath) && html.toLowerCase().includes('qwen'),
    'Dedicated bundle preserves persona route and profile API');
  for (const forbidden of ['/api/capabilities', '/api/lua-modules', '/api/webim', '/api/config']) {
    check(!html.includes(forbidden), 'No legacy API in dedicated realtime bundle: ' + forbidden);
  }
  await testApiGuard();

  // 2. Storage read-only recovery mode (HTTP & HTTPS)
  for (const secure of [false, true]) {
    const ctx = await mountApp({
      secure,
      statusOverrides: { readonly_reason: 'storage', qwen_state: secure ? 'unconfigured' : undefined },
    });
    try {
      await until(() => ctx.d.querySelector('main')?.textContent.includes('只读模式'), 'Missing readonly banner');
      const main = ctx.d.querySelector('main');
      check(!ctx.d.querySelector('nav.rh-sidebar') && !main.querySelector('a, input, select, textarea, button'),
        'Readonly recovery hides sidebar and all controls');
      check(ctx.requests.every((r) => r.method === 'GET' && r.target.pathname === '/api/status'),
        'Readonly recovery only queries /api/status');
    } finally {
      ctx.w.close();
    }
  }

  // 3. HTTP read-only & HTTPS unavailable fail-closed
  {
    const ctx = await mountApp({ secure: false, hash: '#wifi' });
    try {
      await until(() => ctx.d.querySelector('main')?.textContent.includes('HTTP 页面仅显示运行状态'), 'HTTP guidance missing');
      check(!ctx.d.querySelector('main input, main select, main textarea'), 'No form inputs over HTTP');
      const link = ctx.d.querySelector('main a');
      check(link?.href === 'https://esp-claw.local/#wifi' && ctx.d.body.textContent.includes('SHA-256'),
        'HTTP links to HTTPS Wi-Fi console with SHA-256 verification notice');
      check(ctx.requests.every((r) => r.target.pathname === '/api/status'), 'Zero config fetches over HTTP');
    } finally {
      ctx.w.close();
    }
  }
  {
    const ctx = await mountApp({ secure: true, hash: '#voice', statusOverrides: { qwen_https: false } });
    try {
      await until(() => ctx.d.querySelector('main')?.textContent.includes('HTTPS 服务不可用'), 'Unavailable HTTPS notice missing');
      check(!ctx.d.querySelector('main input, main a'), 'Fail closed when HTTPS service is down');
    } finally {
      ctx.w.close();
    }
  }

  // 4. Default home #wifi: 3-console sidebar, 3D cube canvas, simplified Wi-Fi scan & connect
  {
    let scanReply = () => Response.json({ networks: [] });
    const ctx = await mountApp({
      secure: true,
      hash: '',
      handlers: { scan: () => scanReply() },
    });
    try {
      await until(() => ctx.d.querySelector('.rh-wifi-view'), 'Default home should be #wifi');
      check(ctx.w.location.hash === '#wifi' && !ctx.d.querySelector('aside'), 'Default route is #wifi with no <aside>');
      const navLinks = [...ctx.d.querySelectorAll('nav.rh-sidebar a')].map((a) => a.getAttribute('href'));
      assert.deepEqual(navLinks, ['#wifi', '#tasks', '#voice']);
      check(!!ctx.d.querySelector('canvas.rh-tesseract-canvas'), 'Wi-Fi console renders 3D wireframe cube canvas');
      check(!ctx.d.body.textContent.includes('目标模式'), 'Complex 4-mode Wi-Fi dropdown is removed');

      // Scan XSS safety + pick
      const sample = { ssid: '<b>Studio-AP</b>', rssi: -47, secure: true };
      scanReply = () =>
        Response.json({
          networks: [
            null,
            { ssid: '\0', rssi: -50, secure: true },
            { ssid: '测'.repeat(11), rssi: -50, secure: true },
            sample,
            { ssid: 'OpenNet', rssi: -68, secure: false },
          ],
        });
      ctx.button('扫描附近网络').click();
      await until(() => ctx.d.querySelectorAll('.rh-net-row').length === 2, 'Valid scanned networks rendered');
      check(!ctx.d.querySelector('.rh-net-list b'), 'Untrusted SSID rendered as text, never HTML');
      ctx.d.querySelector('.rh-net-pick').click();
      check(ctx.field('Wi-Fi 名称').value === sample.ssid && ctx.field('Wi-Fi 密码').value === '', 'Pick fills SSID only');

      // Validation boundaries
      ctx.input(ctx.field('Wi-Fi 名称'), '测'.repeat(11));
      check(ctx.button('保存并连接新 Wi-Fi').disabled, 'Reject >31-byte UTF-8 SSID');
      ctx.input(ctx.field('Wi-Fi 名称'), 'Office-2.4G');
      ctx.input(ctx.field('Wi-Fi 密码'), 'short');
      check(ctx.button('保存并连接新 Wi-Fi').disabled, 'Reject <8-byte password');
      ctx.input(ctx.field('Wi-Fi 密码'), 'validpass123');
      check(!ctx.button('保存并连接新 Wi-Fi').disabled, 'Valid SSID + password enables CONNECT');
      ctx.button('保存并连接新 Wi-Fi').click();
      await until(() => ctx.requests.some((r) => r.target.pathname === '/api/restart'), 'Wi-Fi connect triggers restart');
      assert.deepEqual(ctx.wifiPosts[0].obj, { wifi_ssid: 'Office-2.4G', wifi_password: 'validpass123' });
    } finally {
      ctx.w.close();
    }
  }

  // 5. Task Monitor Console (#tasks): DIRAM/PSRAM + Sparkline + Diagnostics + 4 Task Cards
  {
    let diagFail = false;
    const ctx = await mountApp({
      secure: true,
      hash: '#tasks',
      handlers: {
        getSettings: () => (diagFail ? new Response('raw-secret-err', { status: 500 }) : Response.json(ctx.getSettings())),
      },
    });
    try {
      await until(() => ctx.d.querySelector('.rh-tasks-view') && ctx.d.body.textContent.includes('310 ms'),
        'Task monitor loads diagnostics');
      check(ctx.d.body.textContent.includes('62.5%') && ctx.d.body.textContent.includes('150.0 / 400.0 KiB'),
        'DIRAM telemetry matches status');
      check(ctx.d.body.textContent.includes('25.0%') && ctx.d.body.textContent.includes('12.00 / 16.00 MiB'),
        'PSRAM telemetry matches status');
      check(ctx.d.querySelectorAll('.rh-task-card').length === 4, 'Renders all 4 task cards including Phase 2 Lua slot');
      diagFail = true;
      ctx.button('刷新统计').click();
      await until(() => ctx.d.body.textContent.includes('刷新失败'), 'Diagnostics error surfaced safely');
      check(!ctx.d.body.textContent.includes('raw-secret-err'), 'Never leaks raw server error body');
    } finally {
      ctx.w.close();
    }
  }

  // 6. Voice Console (#voice & #qwen redirect): Radar canvas, locked defaults, probe, volume, hot-save, custom_voice, city
  {
    let probeReply = () => Response.json({ result: 'ok' });
    let volumeReply = () => Response.json({ level: 90, muted: false, saved: true });
    const ctx = await mountApp({
      secure: true,
      hash: '#qwen',
      handlers: {
        probe: (init) => probeReply(init),
        volume: (init) => volumeReply(init),
      },
    });
    try {
      await until(() => ctx.d.querySelector('.rh-voice-view') && ctx.d.querySelector('.qc-voice-card'),
        '#qwen redirects cleanly to #voice');
      check(ctx.w.location.hash === '#voice', 'Legacy #qwen hash normalizes to #voice');
      check(!!ctx.d.querySelector('canvas.rh-radar-canvas'), 'Voice console renders animated scanning radar canvas');

      // Pure-CSS operator voice cards (ZERO svg/img/canvas inside)
      const cards = [...ctx.d.querySelectorAll('.qc-voice-card')];
      check(cards.length === 3 && cards.every((c) => !c.querySelector('img,svg,canvas,picture,video')),
        '3 pure-text Arknights voice cards contain zero media/svg');

      // Simplified UI: no VAD dropdown, no idle dropdown, no manual enable toggle
      check(!ctx.d.querySelector('select') && !ctx.d.querySelector('input[type=checkbox]'),
        'Removed VAD/idle/model selects and manual enable toggle');

      // Cloud bar collapsed when already configured
      check(!ctx.d.querySelector('.rh-cloud-drawer'), 'Configured credentials collapse cleanly into 1-row bar');

      // Connection probe test & sanitization
      probeReply = () => Response.json({ result: 'auth', error: 'cloud-secret-leak' });
      ctx.button('一键测试连接').click();
      await until(() => ctx.d.body.textContent.includes('鉴权失败'), 'Probe reports auth failure');
      check(!ctx.d.body.textContent.includes('cloud-secret-leak'), 'Probe hides raw cloud error');

      // Volume live control check
      const volPanel = ctx.d.querySelector('.qc-volume');
      await until(() => volPanel.querySelector('strong').textContent === '90%', 'Volume reads initial 90%');
      volumeReply = (init) =>
        init.method === 'POST'
          ? Response.json({ level: 75, muted: false, saved: false })
          : Response.json({ level: 75, muted: false, saved: true });
      ctx.input(volPanel.querySelector('input[type=range]'), '75');
      await until(() => volPanel.querySelector('[role=status]').textContent.includes('已生效并保存'), 'Volume verifies durable save');

      // Hot-save voice + custom_voice + default_city (locked defaults verified!)
      ctx.d.querySelector('.qc-voice-card[data-voice="Cici"]').click();
      const customField = ctx.field('百炼复刻音色 ID');
      ctx.input(customField, 'bad id!');
      check(ctx.button('保存语音配置').disabled, 'Rejects invalid custom_voice ID');
      ctx.input(customField, 'qwen-tts-vc-hajimi-2026');
      const cityField = ctx.field('默认天气城市');
      ctx.input(cityField, 'https://bad.url');
      check(ctx.button('保存语音配置').disabled, 'Rejects URL in default_city');
      ctx.input(cityField, '  深圳  ');
      check(!ctx.button('保存语音配置').disabled, 'Valid voice + custom_voice + city enables single yellow CTA');
      ctx.button('保存语音配置').click();
      await until(() => ctx.posts.length === 1 && ctx.d.body.textContent.includes('下次唤醒时免重启生效'),
        'Hot-save completes without restart');
      assert.deepEqual(ctx.posts[0].obj, {
        enabled: true,
        api_key: '',
        clear_api_key: false,
        ws_url: `wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=${omni38}`,
        model: omni38,
        voice: 'Cici',
        custom_voice: 'qwen-tts-vc-hajimi-2026',
        default_city: '深圳',
        vad_mode: 'semantic_vad',
        idle_seconds: 15,
      });
      check(!ctx.d.querySelector('[role=dialog]') && !ctx.requests.some((r) => r.target.pathname === '/api/restart'),
        'Hot-save never triggers restart dialog');

      // Expand credentials, change workspace -> confirms custom_voice + prompts restart
      ctx.button('修改接入凭据').click();
      await until(() => ctx.d.querySelector('.rh-cloud-drawer'), 'Credentials drawer expands');
      let confirms = 0;
      ctx.w.confirm = () => {
        confirms++;
        return true;
      };
      ctx.input(ctx.field('模型地址'), 'ws-newspace');
      ctx.input(ctx.field('DashScope API Key'), 'sk-new-secret');
      ctx.button('保存语音配置并重启生效').click();
      await until(() => ctx.d.querySelector('[role=dialog]'), 'Workspace/key change prompts explicit restart');
      check(confirms === 1 && ctx.posts.at(-1).obj.ws_url.includes('ws-newspace.cn-beijing.maas.aliyuncs.com'),
        'Workspace change confirms custom_voice and auto-completes Beijing WSS');
    } finally {
      ctx.w.close();
    }
  }

  // 7. Persona & Memory Archive (#persona): 4 slots, 10 memories (128B UTF-8), uint64 rev, active-speech 409
  {
    let active = 1;
    let revision = '18446744073709551614';
    let soul = 'base-soul';
    let styles = { Momo: '', Cici: '', Tina: '' };
    const blank = {
      relation: '',
      care: '',
      memory1: '',
      memory2: '',
      memory3: '',
      memory4: '',
      memory5: '',
      memory6: '',
      memory7: '',
      memory8: '',
      memory9: '',
      memory10: '',
    };
    const people = [{ ...blank }, { ...blank, relation: 'host' }, { ...blank }, { ...blank }];
    const ctx = await mountApp({
      secure: true,
      hash: '#persona',
      statusOverrides: { qwen_state: 'ready' },
      handlers: {
        profile: (body) => {
          const slot = body.slot ?? active;
          if (body.op === 'save') {
            check(body.sourceSlot === body.slot && typeof body.revision === 'string', 'Bind write to loaded slot & uint64 string rev');
            const { op, revision: rev, sourceSlot, activate, slot: target, soul: sh, styles: st, ...person } = body;
            if (ctx.status.qwen_state === 'ready' && (activate || Object.keys(blank).some((k) => person[k] !== people[target][k]))) {
              return new Response('private-err', { status: 409 });
            }
            soul = sh;
            styles = st;
            people[target] = person;
            if (activate) active = target;
            revision = String(BigInt(revision) + 1n);
          }
          return Response.json({ slot, active, revision, soul, styles, ...people[slot] });
        },
      },
    });
    try {
      const card = () => ctx.d.querySelector('.qc-profile');
      const entry = (k) => card()?.querySelector(`[data-field="${k}"] textarea`);
      await until(() => entry('memory10') && entry('relation')?.value === 'host', 'Persona archive loads all 10 memory slots');
      check(card().querySelectorAll('.qc-profile-tabs button').length === 4, '4 member tabs present');

      // Active-speech hot-save of soul + voice style succeeds through UINT64_MAX
      ctx.input(entry('soul'), 'hot soul during call');
      ctx.input(entry('Momo'), 'gentle tone');
      ctx.button('只保存修改').click();
      await until(() => revision === '18446744073709551615' && card().textContent.includes('已保存，下次唤醒生效'),
        'Hot-save soul & style succeeds during active call and round-trips UINT64_MAX');

      // Duplicate & 128-byte UTF-8 emoji checks
      ctx.input(entry('memory1'), 'tea');
      ctx.input(entry('memory10'), 'tea');
      check(ctx.button('只保存修改').disabled, 'Duplicate memories block save');
      ctx.input(entry('memory10'), '🍵'.repeat(32) + 'x');
      check(ctx.button('只保存修改').disabled && card().textContent.includes('129 / 128'), 'Rejects 129-byte UTF-8 memory');
      ctx.input(entry('memory10'), '🍵'.repeat(32));
      check(!ctx.button('只保存修改').disabled, 'Accepts exact 128-byte 4-byte emoji memory');

      // Personal field write during active speech returns 409 & preserves draft without leaking error body
      ctx.button('只保存修改').click();
      await until(() => card().textContent.includes('待机后重新读取档案'), 'Active-speech personal write triggers 409 conflict guidance');
      check(!card().textContent.includes('private-err') && entry('memory10').value === '🍵'.repeat(32),
        'Conflict preserves draft and hides server body');
      check(![ctx.w.location.href, JSON.stringify(ctx.w.localStorage), JSON.stringify(ctx.w.sessionStorage)].join().includes('hot soul'),
        'No private profile content persisted in browser storage or URL');
    } finally {
      ctx.w.close();
    }
  }

  console.log('Qwen realtime UI: %d/%d checks PASS', checks, checks);
}

runTests().catch((err) => {
  console.error(err);
  process.exitCode = 1;
});
