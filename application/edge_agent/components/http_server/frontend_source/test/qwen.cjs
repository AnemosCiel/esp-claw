/* Exercise the actual firmware bundle with an in-memory device. No network or board required. */
const { JSDOM } = require('jsdom');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { gunzipSync } = require('node:zlib');
const { SourceTextModule } = require('node:vm');
const { setTimeout: sleep } = require('node:timers/promises');
const assert = require('node:assert/strict');

const realtime = process.argv.includes('--realtime');
const dist = realtime ? '../dist-realtime' : '../dist';
const html = gunzipSync(readFileSync(join(__dirname, dist, 'index.html.gz'))).toString();
const endpoint = '/api/qwen-realtime';
const omni38 = 'qwen3.8-omni-flash-realtime';
const omni35 = 'qwen3.5-omni-flash-realtime';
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

// A caller bypassing the form must still be unable to send a key over HTTP.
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
    const mod = new SourceTextModule(code, { context: dom.getInternalVMContext() });
    await mod.link(() => {});
    await mod.evaluate();
    assert.throws(() => mod.namespace.fetchQwenSettings(), /HTTPS/);
    assert.throws(
      () => mod.namespace.saveQwenSettings({ api_key: 'test-only' }, false),
      /HTTPS/,
    );
    assert.throws(() => mod.namespace.saveQwenWifi({ wifi_ssid: 'example', wifi_password: 'test-only' }), /HTTPS/);
    assert.throws(() => mod.namespace.scanQwenWifi(), /HTTPS/);
    assert.throws(() => mod.namespace.postQwenProfile({ op: 'read' }), /HTTPS/);
    check(calls === 0, 'API guard prevents all requests over HTTP');
  } finally {
    dom.window.close();
  }
}

async function testRecording(w, main, mode, link, text) {
  // Only synthetic decoded PCM and mocked browser APIs. Never open a real file.
  const objects = new Map();
  let created = 0, opened = 0, closed = 0, paused = 0, next;
  w.URL.createObjectURL = (blob) => {
    const url = 'blob:mock/' + ++created;
    objects.set(url, blob);
    return url;
  };
  w.URL.revokeObjectURL = (url) => objects.delete(url);
  w.HTMLMediaElement.prototype.pause = () => ++paused;
  w.HTMLMediaElement.prototype.load = () => {};
  w.AudioContext = class {
    constructor(options) {
      check(options.sampleRate === 16000, 'Request Web Audio resampling at 16 kHz');
      ++opened;
    }
    async decodeAudioData(bytes) {
      if (!bytes.byteLength || !next) throw new Error('simulated decode failure');
      return next;
    }
    async close() { ++closed; }
  };
  const mono = (values) => ({
    length: values.length, numberOfChannels: 1, sampleRate: 16000, getChannelData: () => values,
  });
  const chooseFile = async (decoded, size = 128) => {
    next = decoded;
    const input = main.querySelector('input[type=file]');
    const file = { size, arrayBuffer: async () => new ArrayBuffer(8) };
    Object.defineProperty(input, 'files', { configurable: true, value: [file] });
    input.dispatchEvent(new w.Event('change', { bubbles: true }));
    await sleep(5);
  };
  const panel = () => main.querySelector('details details');
  const download = () => main.querySelector('a[download]');
  await until(panel, 'Local recording tool available');
  panel().open = true;
  check(panel().textContent.includes(text('不使用麦克风', 'No microphone')) &&
    panel().textContent.includes(text('自行托管', 'Host the downloaded file yourself')), 'Local processing guidance');
  for (const size of [0, 8 * 1024 * 1024 + 1]) {
    await chooseFile(null, size);
    check(!opened && panel().querySelector('[role=status]').textContent.includes('8 MiB'), 'File size limit');
  }
  for (const [buffer, reason] of [
    [null, text('无法解码', 'could not decode')],
    [mono([]), '60'],
    [{ ...mono([]), length: 960001 }, '60'],
    [mono([0, 0.0001]), text('静音', 'silent')],
    [mono([Infinity]), text('无法解码', 'could not decode')],
  ]) {
    await chooseFile(buffer);
    check(!download() && panel().querySelector('[role=status]').textContent.includes(reason) &&
      opened === closed, 'Reject invalid audio and close decoder');
  }
  await chooseFile({ ...mono([0, 0, 0, 0]), numberOfChannels: 2,
    getChannelData: (i) => i ? [1.5, -1.5, 0, 1] : [1, -1, 1, -1] });
  const first = download().href;
  const blob = objects.get(first);
  check(main.querySelector('audio').src === first && blob.type === 'audio/wav' &&
    !link().value && opened === closed, 'Preview/download share a local blob, no enrollment');
  const bytes = await new Promise((resolve, reject) => {
    const reader = new w.FileReader();
    reader.onload = () => resolve(Buffer.from(reader.result));
    reader.onerror = reject;
    reader.readAsArrayBuffer(blob);
  });
  check(bytes.toString('ascii', 0, 4) === 'RIFF' && bytes.readUInt32LE(4) === 44 &&
    bytes.toString('ascii', 8, 16) === 'WAVEfmt ' && bytes.readUInt32LE(16) === 16 &&
    bytes.readUInt16LE(20) === 1 && bytes.readUInt16LE(22) === 1 &&
    bytes.readUInt32LE(24) === 16000 && bytes.readUInt32LE(28) === 32000 &&
    bytes.readUInt16LE(32) === 2 && bytes.readUInt16LE(34) === 16 &&
    bytes.toString('ascii', 36, 40) === 'data' && bytes.readUInt32LE(40) === 8, 'Mono PCM16 WAV header');
  assert.deepEqual([44, 46, 48, 50].map((offset) => bytes.readInt16LE(offset)), [32767, -32768, 16384, 0]);
  let finish;
  await chooseFile(new Promise((resolve) => { finish = resolve; }));
  check(!objects.has(first) && !download() && paused && opened === closed + 1, 'Release previous preview');
  await chooseFile(mono([0.25]));
  const replacement = download().href;
  finish(mono([1]));
  await sleep(5);
  check(download().href === replacement && opened === closed && objects.size === 1, 'Ignore stale decode');
  panel().open = false;
  await until(() => !objects.size, 'Release preview when collapsed');
  panel().open = true;
  await chooseFile(mono([1]));
  mode().click();
  check(!objects.size && !panel() && opened === closed, 'Release preview on mode change');
  mode().click();
  panel().open = true;
  await chooseFile(new Promise((resolve) => { finish = resolve; }));
  main.querySelector('details').open = false;
  await until(() => !panel() && opened === closed, 'Unmount closes pending decoder');
  finish(mono([1]));
  await sleep(5);
  check(!objects.size && !link().value, 'Unmount ignores late decode');
  main.querySelector('details').open = true;
  await until(panel, 'Remount the recording tool');
  panel().open = true;
  const prior = opened;
  w.OfflineAudioContext = class {
    constructor(channels, length, rate) {
      check(channels === 1 && length === 1 && rate === 16000, 'Offline 16 kHz decode context');
    }
    async decodeAudioData() { return mono([0.25, -0.25]); }
  };
  await chooseFile(null);
  check(download() && opened === prior, 'Prefer offline conversion without opening a playback device');
  panel().open = false;
  await until(() => !objects.size, 'Release offline preview');
}

async function testProfiles(w, main, input, text) {
  const card = main.querySelector('.qc-profile');
  const toggle = () => card.querySelector('[aria-expanded]').click();
  const tab = (slot) => card.querySelectorAll('[aria-pressed]')[slot ? slot - 1 : 3].click();
  const save = () => [...card.querySelectorAll('button')]
    .find((node) => node.textContent.includes(text('只保存修改', 'Save edits only')));
  const activate = () => card.querySelector('.qc-profile-use');
  const controls = () => [...card.querySelectorAll('textarea')];
  const entry = (key) => card.querySelector('[data-field="' + key + '"] textarea');
  const selectVoice = (value) => main.querySelector('.qc-voice-card[data-voice="' + value + '"]').click();
  const notice = () => card.querySelector('[role=status]')?.textContent;
  const originalFetch = w.fetch;
  const requests = [];
  let active = 1, revision = 0, failure = 0, allow = false, confirmations = 0;
  let soul = 'private-soul';
  let styles = { Momo: '', Cici: '', Tina: '' };
  const empty = { relation: '', care: '', memory1: '', memory2: '', memory3: '', memory4: '' };
  const people = [{ ...empty }, { ...empty, relation: 'private-one' }, { ...empty }, { ...empty }];
  w.confirm = () => { confirmations++; return allow; };
  w.fetch = async (url, init) => {
    if (new URL(url, w.location.href).pathname !== '/api/qwen/profile') return originalFetch(url, init);
    const body = JSON.parse(init.body);
    requests.push(body);
    check(url === 'https://esp-claw.local/api/qwen/profile' && init.method === 'POST' &&
      init.cache === 'no-store' && init.redirect === 'error' && init.headers['Content-Type'] === 'application/json',
      'Profiles stay on the device HTTPS origin and bypass caches');
    if (failure) return new Response('private-error', { status: failure });
    const slot = body.slot ?? active;
    if (body.op === 'save') {
      const { revision: rev, activate, slot: target, soul: shared, styles: changes, op, ...person } = body;
      if (styles) assert.deepEqual(Object.keys(changes).sort(), ['Cici', 'Momo', 'Tina']);
      else check(!('styles' in body), 'Older firmware receives no style fields');
      styles = changes;
      check(rev === revision && Object.keys(person).sort().join() === Object.keys(empty).sort().join(),
        'Save only the selected profile and its expected revision');
      if (!target) assert.deepEqual(person, empty);
      people[target] = person;
      soul = shared;
      if (activate) active = slot;
      revision++;
    }
    return Response.json({ slot, active, revision, soul, styles, ...people[slot] });
  };
  check(card && !controls().length, 'Closed card contains no profile fields');
  toggle();
  await until(() => controls().length === 8, 'Profile did not load');
  const more = card.querySelector('.qc-profile-more');
  check(card.closest('.qc-persona') && !more.open && !entry('relation').closest('details') &&
    !entry('name') && more.contains(entry('care')) && more.contains(entry('soul')) &&
    card.querySelectorAll('.qc-profile-tabs > button').length === 4 &&
    card.querySelectorAll('.qc-profile-columns > div').length === 2,
    'Keep secondary notes collapsed, with four profile buttons and separate responsive field groups');
  more.querySelector('summary').click();
  check(controls().every((field) => field.getAttribute('aria-label') && field.getAttribute('spellcheck') === 'false'),
    'All profile text areas expose a name and opt out of spellcheck');
  check(card.textContent.includes(text('重新读取档案', 'Reload profile')), 'Reload is specific to the selected profile');
  assert.deepEqual(requests, [{ op: 'read' }]);
  check(entry('relation').value === 'private-one' && save().disabled && !activate(), 'Active profile has no empty save');
  input(entry('Tina'), '一'.repeat(33));
  check(save().disabled && card.textContent.includes('99 / 96'), 'Enforce UTF-8 byte limits');
  selectVoice('Cici');
  check(!entry('Tina') && entry('Cici').value === '' && save().disabled, 'A hidden invalid style still blocks save');
  input(entry('Cici'), 'private-style');
  selectVoice('Tina');
  check(entry('Tina').value.length === 33 && requests.length === 1, 'Card changes retain drafts without requests');
  input(entry('Tina'), 'one\u202etwo');
  check(save().disabled, 'Reject hidden direction controls');
  input(entry('Tina'), '一'.repeat(32));
  check(!save().disabled, 'Allow an exact byte limit');
  main.querySelector('.qc-back-setup').click();
  await until(() => confirmations === 1 && w.location.hash === '#persona', 'Cancel must keep the editor open');
  tab(2);
  toggle();
  check(confirmations === 3 && requests.length === 1 && entry('Tina').value.length === 32,
    'Protect draft on collapse and view changes');
  allow = true;
  tab(2);
  await until(() => activate() && !entry('relation').value, 'Empty profile cannot be viewed');
  check(active === 1 && !revision, 'Viewing a profile does not activate or write it');
  input(entry('Tina'), 'private-energy');
  selectVoice('Cici');
  input(entry('Cici'), 'private-gentle');
  selectVoice('Tina');
  input(entry('relation'), 'private-two');
  input(entry('care'), 'listen first');
  input(entry('memory1'), 'tea');
  input(entry('memory2'), 'tea');
  check(save().disabled, 'Duplicate memories require a correction');
  input(entry('memory2'), 'other');
  failure = 503;
  save().click();
  await until(() => notice()?.includes(text('设备正忙', 'Device busy')), 'Missing busy notice');
  check(entry('relation').value === 'private-two' && !card.textContent.includes('private-error'),
    'Retry keeps edits and hides server error bodies');
  failure = 0;
  save().click();
  await until(() => revision === 1 && save().disabled, 'Independent save did not finish');
  assert.deepEqual(styles, { Momo: '', Cici: 'private-gentle', Tina: 'private-energy' });
  check(active === 1 && people[2].care === 'listen first' && people[2].relation === 'private-two',
    'Saving an inactive profile keeps the active profile and separate care preference');
  allow = false;
  entry('memory1').closest('.qc-profile-entry').querySelector('button').click();
  save().click();
  check(revision === 1 && !save().disabled && people[2].memory1 === 'tea', 'Deletion needs confirmation');
  allow = true;
  failure = 409;
  save().click();
  await until(() => notice()?.includes(text('档案已在别处更新', 'changed elsewhere')), 'Missing stale profile notice');
  check(save().disabled && activate().disabled && !entry('memory1').value, 'Stale edits cannot overwrite a newer profile');
  failure = 0;
  tab(2);
  await until(() => entry('memory1').value === 'tea', 'Reload did not reconcile a conflict');
  input(entry('memory1'), '');
  activate().click();
  await until(() => !activate(), 'Failed to activate profile');
  check(active === 2 && !people[2].memory1 && people[2].memory2 === 'other', 'Clear only the requested memory');
  tab(0);
  await until(() => controls().length === 2, 'Guest should only edit shared notes and voice style');
  check(entry('soul').value === soul && entry('Tina').value === 'private-energy', 'Shared notes survive guest selection');
  allow = false;
  activate().click();
  check(active === 2 && confirmations >= 6, 'Switch needs explicit confirmation');
  allow = true;
  activate().click();
  await until(() => active === 0 && !activate(), 'Cannot switch to guest');
  check(people[2].relation === 'private-two' && people[1].relation === 'private-one', 'Guest preserves personal profiles');
  toggle();
  check(!controls().length && !card.textContent.includes('private-') &&
    ![w.location.href, JSON.stringify(w.localStorage), JSON.stringify(w.sessionStorage)].join().includes('private-'),
    'Collapse clears personal fields and avoids persistent browser state');
  styles = undefined;
  toggle();
  await until(() => controls().length === 1 && entry('soul'), 'Older firmware omits style editing');
  input(entry('soul'), 'updated');
  save().click();
  await until(() => soul === 'updated' && save().disabled, 'Save profiles on firmware without styles');
  toggle();
  failure = 404;
  toggle();
  await until(() => notice()?.includes(text('当前固件不支持', 'does not support')), 'Explain unsupported firmware');
  check(!controls().length, 'Read failure cannot create a blank editable profile');
}

async function test(supported, secure = false, available = true, scenario = 'advanced', lang = 'zh-cn') {
  const text = (zh, en) => lang === 'en' ? en : zh;
  const provision = ['new', 'retry', 'wifi', 'netSta', 'netDual', 'netAp', 'scan', 'dualStart'].includes(scenario);
  const sleeping = ['personal', 'migration', 'original'].includes(scenario);
  const direct = ['persona', 'personaLocked'].includes(scenario);
  const dom = new JSDOM(html, {
    url: secure
      ? 'https://esp-claw.local/?lang=' + lang + (direct ? '#persona' : '#start')
      : 'http://esp-claw.local:8080/?lang=zh-cn#' + (['status', 'start', 'persona'].includes(scenario) ? scenario : 'qwen'),
    runScripts: 'outside-only',
    pretendToBeVisual: true,
  });
  const w = dom.window;
  const d = w.document;
  // jsdom does not implement the native dialog methods used by the app shell.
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
    boot_id: 'first',
    wifi_connected: !provision,
    ip: '192.168.0.1',
    ap_active: provision,
    ap_ssid: '',
    ap_ip: '',
    wifi_mode: 'sta',
    storage_base_path: '/data',
  };
  if (supported)
    Object.assign(status, {
      qwen_state: 'unconfigured',
      qwen_reason: 'Missing API key',
      qwen_https: available,
    });
  if (supported && secure && available && scenario !== 'oldServer' && scenario !== 'storage')
    Object.assign(status, { qwen_model: '', qwen_wifi_modes: true });
  if (realtime && scenario === 'storage') {
    status.readonly_reason = 'storage';
    if (!secure) delete status.qwen_state;
  }
  if (realtime && secure && (scenario === 'diagnostics' || direct)) {
    status.memory = {
      internal: { total: 409600, free: 153600, min_free: 102400, largest: 122880 },
      psram: { total: 16777216, free: 12582912, min_free: 10485760, largest: 8388608 },
    };
  }
  let settings = {
    enabled: false,
    api_key: '',
    has_voiceprint: false,
    recovery_required: true,
    ws_url: 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime',
    model: omni38,
    voice: scenario === 'original' ? 'Serena' : sleeping || scenario === 'oldServer' ? 'Tina' : 'Momo',
    vad_mode: 'semantic_vad',
  };
  if (scenario !== 'advanced') {
    settings.recovery_required = false;
    if (scenario === 'personaLocked') Object.assign(settings, {
      has_voiceprint: true, model: 'qwen-audio-3.1-realtime-flash', voice: 'xuxiaoqiao_v3.1',
      vad_mode: 'smart_turn_v2',
    });
    if (sleeping || scenario === 'oldServer') settings.model = omni35;
    settings.ws_url = 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=' + settings.model;
    if (sleeping || scenario === 'oldServer') settings.vad_mode = 'server_vad';
  }
  let failWifi = scenario === 'retry';
  let diagnosticsReply;
  if (scenario === 'diagnostics') {
    settings.diagnostics = {
      output_hz: 0, connections: 0, vad_interrupts: 0, max_gap_ms: 0,
      dropped_frames: 0, stalls: 0, stall_ms: 0, worst_stall_ms: 0, overflows: 0,
    };
  }
  if (scenario === 'oldServer') {
    delete settings.has_voiceprint;
    status.qwen_state = 'error';
    status.qwen_reason = 'Audio I/O or AEC initialization failed';
  }
  if (sleeping) {
    settings.api_key = 'sk-****';
    settings.enabled = true;
    status.qwen_model = settings.model;
    status.qwen_state = 'sleeping';
    status.qwen_reason = 'Say 千问大小姐 to start';
  }
  let failVoice = scenario === 'retry';
  const wifiPosts = [];
  const scans = [];
  let scanReply;
  const calls = [];
  const posts = [];
  const requests = [];
  w.fetch = async (resource, init = {}) => {
    const target = new URL(resource, w.location.href);
    const url = target.pathname;
    requests.push({ target, method: init.method || 'GET' });
    calls.push(url);
    if (url === '/api/restart') return Response.json({ ok: true });
    if (url === '/api/status') return Response.json(status);
    if (url === '/api/qwen-wifi/scan') {
      scans.push(init);
      return scanReply();
    }
    if (url === '/api/qwen-wifi') {
      wifiPosts.push({ obj: JSON.parse(init.body), init });
      if (failWifi) return Response.json({ ok: false });
      return Response.json({ ok: true });
    }
    if (url === endpoint) {
      if (diagnosticsReply && init.method !== 'POST') return diagnosticsReply(init);
      if (init.method === 'POST') {
        const obj = JSON.parse(init.body);
        posts.push({ obj, init });
        if (failVoice) return new Response('Invalid key', { status: 400 });
        const { clear_api_key, clear_voiceprint, voiceprint_url, ...fields } = obj;
        settings = {
          ...fields,
          ws_url: obj.ws_url.split('?')[0] + '?model=' + obj.model,
          has_voiceprint: clear_voiceprint ? false : !!voiceprint_url || settings.has_voiceprint,
          api_key: clear_api_key ? '' : obj.api_key ? 'sk-****' : settings.api_key,
          recovery_required: false,
        };
      }
      return Response.json(settings);
    }
    if (url.includes('api/config')) return Response.json({});
    return Response.json({ items: [] });
  };
  try {
    const mod = new SourceTextModule(d.querySelector('script').textContent, {
      context: dom.getInternalVMContext(),
      initializeImportMeta: (meta) => {
        meta.url = w.location.href;
      },
    });
    await mod.link(() => {});
    await mod.evaluate();
    if (realtime && scenario === 'storage') {
      await until(() => d.querySelector('main')?.textContent.includes(text('只读模式', 'read-only')),
        'Storage recovery banner missing');
      const main = d.querySelector('main');
      check(main.textContent.includes(text('未擦除原数据', 'not been erased')) &&
        main.textContent.includes(text('备份配置分区', 'back up the configuration partition')),
        'Storage recovery explains how to preserve data');
      check(!main.querySelector('a, input, select, textarea, form, button') &&
        !main.textContent.includes('Missing API key'), 'No configuration or TLS controls in recovery');
      check(requests.length && requests.every((r) => r.method === 'GET' &&
        r.target.pathname === '/api/status'), 'Recovery never touches configuration');
      return;
    }
    if (!supported) {
      await until(
        () => w.location.hash === '#status',
        'Unsupported board did not return to status',
      );
      check(
        !d.querySelector('main').textContent.includes('Qwen Realtime'),
        'Unsupported board should hide Qwen settings',
      );
      check(!calls.includes(endpoint), 'Unsupported board should not fetch Qwen settings');
      return;
    }
    if (!realtime && (scenario === 'status' || scenario === 'start')) {
      await until(() => d.body.textContent.includes('配置 Wi-Fi 和语音对话'), 'No setup link');
      check([...d.querySelectorAll('a')].some((a) =>
        a.href === 'https://esp-claw.local/?lang=zh-cn#qwen' && a.textContent.includes('配置 Wi-Fi')),
        'First page links to HTTPS on the same device');
      check(!calls.includes(endpoint), 'No voice settings on the HTTP first page');
      return;
    }
    if (direct && secure && available) {
      await until(() => d.querySelector('.qc-voice-card'), 'Direct persona URL did not load');
      const cards = [...d.querySelectorAll('.qc-voice-card')];
      check(cards.every((card) => !card.querySelector('img,svg,canvas,picture,video,object,embed,iframe')),
        'Voice cards are text only and contain no illustrations or embedded media');
      check(w.location.hash === '#persona' && cards.length === 3 &&
        d.querySelector('h1').textContent.includes('千问大小姐') &&
        !d.querySelector('main input,main select,main textarea,main details,aside,.qc-status,.qc-grid') &&
        !d.querySelector('main').textContent.includes('DashScope API Key') &&
        !requests.some((r) => r.method === 'POST'), 'Secure direct entry only displays the voice cards and closed editor');
      if (scenario === 'personaLocked') {
        check(cards.every((card) => card.disabled) && d.querySelector('.qc-persona-apply').disabled,
          'Keep existing voiceprint settings locked');
      }
      d.querySelector('.qc-back-setup').click();
      await until(() => d.querySelector('main input[type=password]'), 'Return from direct entry did not load setup');
      check(w.location.hash === '#qwen' && !d.querySelector('.qc-profile,.qc-voice-card') &&
        !requests.some((r) => r.method === 'POST'), 'Return to setup without writing settings or profiles');
      return;
    }
    await until(
      () => d.querySelector('main')?.textContent.includes(sleeping
        ? text('等待唤醒 · 千问大小姐', 'Waiting for wake word · 千问大小姐')
        : scenario === 'oldServer' ? status.qwen_reason : text('未配置 API Key', 'API key not configured')),
      'Qwen status not visible',
    );
    if (!secure || !available) {
      const main = d.querySelector('main');
      check(!main.textContent.includes('当前运行模型'), 'No runtime model on HTTP or unavailable HTTPS');
      check(
        !main.querySelector('input, select, form, textarea, .qc-voice-card, .qc-profile, .qc-open-persona'),
        'No Qwen form outside available HTTPS',
      );
      check(
        !calls.includes(endpoint) && !requests.some((r) => r.method === 'POST'),
        'No settings fetch or POST',
      );
      const link = main.querySelector('a');
      if (available) {
        check(
          link?.href === 'https://esp-claw.local/#qwen',
          'Use device hostname and default TLS port',
        );
        check(
          main.textContent.includes('SHA-256') && main.textContent.includes('串口'),
          'Certificate verification guidance',
        );
        check(main.textContent.includes('HTTP 页面仅显示运行状态'), 'Explain HTTPS requirement');
      } else {
        check(
          !link && main.textContent.includes('HTTPS 服务不可用'),
          'Fail closed on unavailable HTTPS',
        );
      }
      if (secure)
        check(
          calls.every((url) => url === '/api/status'),
          'No unrelated calls on unavailable HTTPS',
        );
      return;
    }
    await until(() => d.querySelector('main input[type=password]'), 'Settings did not load');
    check(
      w.location.hash === '#qwen' && !d.querySelector('aside'),
      'Dedicated HTTPS view ignores other tabs',
    );
    check(d.querySelector('main').textContent.includes('SHA-256'), 'Verify certificate on HTTPS');
    const main = d.querySelector('main');
    const input = (elem, value) => {
      elem.value = value;
      elem.dispatchEvent(new w.Event('input', { bubbles: true }));
    };
    const chooseField = (elem, value) => {
      elem.value = value;
      elem.dispatchEvent(new w.Event('change', { bubbles: true }));
    };
    const field = (label) =>
      d.getElementById(
        [...main.querySelectorAll('label')].find((el) => el.textContent.startsWith(label)).htmlFor,
      );
    const button = (label) =>
      [...d.querySelectorAll('button')].find((el) => el.textContent.includes(label));
    const key = () => field('DashScope API Key');
    const workspace = () => field(text('业务空间 ID', 'Workspace ID'));
    const quickModel = () => field(text('常用模型', 'Quick model'));
    const voice = () => field(text('音色', 'Voice'));
    const values = (select) => [...select.options].map((o) => o.value);
    const currentModel = () => [...main.querySelectorAll('span')]
      .find((el) => el.textContent === text('当前运行模型', 'Current runtime model'))
      ?.parentElement.querySelector('code')?.textContent;
    check(currentModel() === (sleeping ? omni35 : scenario === 'oldServer'
      ? text('设备未上报', 'Not reported by device') : text('暂无模型运行', 'No model running')),
      'Runtime model comes only from status in ' + scenario);
    check(!workspace().closest('details'), 'Workspace ID is available without advanced settings');
    check(!calls.includes('/api/qwen/profile'), 'No profile request before explicit expansion');
    if (scenario === 'profile') {
      const card = (id) => main.querySelector('.qc-voice-card[data-voice="' + id + '"]');
      const open = async () => {
        main.querySelector('.qc-open-persona').click();
        await until(() => w.location.hash === '#persona' && card('Tina'), 'Persona navigation failed');
      };
      check(!main.querySelector('.qc-profile, .qc-voice-card') && main.querySelector('h1').textContent.includes('千问大小姐'),
        'Setup contains only a link to the separate persona page');
      chooseField(quickModel(), omni35);
      input(key(), 'setup-draft');
      await open();
      const selection = () => main.querySelector('.qc-persona-actions strong').textContent.trim();
      check(selection() === text('已保存 · Momo', 'Saved · Momo') &&
        main.querySelector('.qc-persona-apply').textContent.trim() === text('选用并返回配网', 'Select and return to setup'),
        'Show a matching saved voice once and explain the return action');
      check(!main.querySelector('input,select,textarea,.qc-status') && !main.textContent.includes('setup-draft') &&
        card('Cici').disabled && card('Momo').getAttribute('aria-pressed') === 'true',
        'Hide setup fields and disable Cici on the draft 3.5 model');
      card('Tina').click();
      check(card('Tina').getAttribute('aria-pressed') === 'true' && card('Momo').dataset.saved === 'true' &&
        selection() === text('已保存 · Momo　已选 · Tina', 'Saved · Momo　Selected · Tina'),
        'Separate selected voice from saved voice');
      main.querySelector('.qc-persona-apply').click();
      await until(() => w.location.hash === '#qwen' && main.querySelector('input[type=password]'), 'Transfer failed');
      check(voice().value === 'Tina' && quickModel().value === omni35 && key().value === 'setup-draft' &&
        !requests.some((r) => r.method === 'POST'), 'Transfer changes only the draft voice');
      w.history.back();
      await until(() => card('Tina')?.getAttribute('aria-pressed') === 'true', 'Back did not restore persona');
      w.history.forward();
      await until(() => main.querySelector('.qc-open-persona'), 'Forward did not restore setup');
      chooseField(quickModel(), omni38);
      await open();
      check(!card('Cici').disabled && !requests.some((r) => r.method === 'POST'),
        'Switching routes never opens profiles or saves drafts');
      await testProfiles(w, main, input, text);
      check(!posts.length && !wifiPosts.length && !calls.includes('/api/restart'),
        'Profile edits never save network or voice settings or restart the device');
      return;
    }
    const conversation = [...main.querySelectorAll('summary')]
      .find((s) => s.textContent === text('最近一次对话', 'Last conversation'))?.parentElement;
    if (scenario === 'diagnostics') {
      if (realtime) {
        const memory = [...main.querySelectorAll('summary')]
          .find((s) => s.textContent === text('运行时堆内存', 'Runtime heap'))?.parentElement;
        check(memory && !memory.open, 'Heap statistics are collapsed by default');
        memory.open = true;
        const rows = memory.querySelectorAll('section');
        check(rows[0].textContent.includes('62.5%') && rows[0].textContent.includes('150.0 / 400.0 KiB') &&
          rows[0].textContent.includes('100.0 KiB') && rows[0].textContent.includes('120.0 KiB'),
          'Internal heap separates free, minimum and largest block');
        check(rows[1].textContent.includes('PSRAM') && rows[1].textContent.includes('25.0%') &&
          rows[1].textContent.includes('12288.0 / 16384.0 KiB'), 'External heap has an independent denominator');
        status.memory.internal.total = 0;
        d.dispatchEvent(new w.Event('visibilitychange'));
        await until(() => memory.querySelectorAll('section').length === 1, 'Invalid heap was not hidden');
        check(memory.open && memory.textContent.includes('PSRAM') && !memory.textContent.includes('NaN'),
          'Status refresh preserves disclosure and skips unavailable heap');
      }
      const getCount = () => calls.filter((p) => p === endpoint).length;
      check(conversation && !conversation.open && getCount() === 1, 'Collapsed stats share the initial GET');
      conversation.open = true;
      const refresh = conversation.querySelector('button');
      check(refresh.textContent === text('刷新统计', 'Refresh stats') &&
        conversation.textContent.includes(text('还没有就绪', 'No connection')) &&
        !conversation.querySelector('dd'), 'Empty snapshot is not a completed conversation');
      check(conversation.textContent.includes(text('正常插话', 'normal interjections')) &&
        conversation.textContent.includes(text('不保存录音', 'no recordings')), 'Explain interruptions and privacy');
      button(text('更换网络', 'Change network')).click();
      main.querySelector('details').open = true;
      const mode = [...main.querySelectorAll('label')]
        .find((l) => l.textContent.startsWith(text('只回应我', 'Only respond to me')));
      mode.querySelector('input').click();
      const draft = [
        ['DashScope API Key', 'demo-val'],
        [text('Wi-Fi 名称', 'Wi-Fi SSID'), 'demo-network'],
        [text('Wi-Fi 密码', 'Wi-Fi Password'), 'demo-only'],
        [text('本人录音 HTTPS', 'Recording HTTPS'), 'https://cdn.example.com/me.wav'],
        [text('音色', 'Voice'), 'longwan_v3.1'],
      ];
      for (const [label, value] of draft) {
        const control = field(label);
        (control.tagName === 'SELECT' ? chooseField : input)(control, value);
      }
      await sleep(20);
      check(getCount() === 1, 'Opening diagnostics does not start a background GET');
      let finish;
      let options;
      diagnosticsReply = (init) => {
        options = init;
        return new Promise((resolve) => { finish = resolve; });
      };
      refresh.click();
      refresh.click();
      await until(() => finish, 'Manual refresh missing');
      check(refresh.disabled && getCount() === 2 && !options.body && options.cache === 'no-store',
        'Only one uncached GET in flight');
      const diagnostics = {
        output_hz: 24000, connections: 2, vad_interrupts: 3, max_gap_ms: 658,
        dropped_frames: 4294967295, stalls: 6, stall_ms: 13312, worst_stall_ms: 2416, overflows: 1,
      };
      finish(Response.json({ ...settings, voice: 'Tina', diagnostics }));
      await until(() => !refresh.disabled, 'Manual refresh did not finish');
      const values = () => [...conversation.querySelectorAll('dd')].map((e) => e.textContent);
      const expected = ['6', '2416 ms', '13312 ms', '3', '4294967295', '24000 Hz', '2', '658 ms', '1'];
      assert.deepEqual(values(), expected);
      const failed = () => conversation.textContent.includes(text('刷新失败', 'Refresh failed'));
      for (const response of [
        new Response('internal-error', { status: 500 }),
        Response.json({}),
        Response.json({ diagnostics: { ...diagnostics, stalls: 'invalid' } }),
      ]) {
        diagnosticsReply = () => response;
        refresh.click();
        await until(() => !refresh.disabled && failed(), 'Failure should be local and visible');
        assert.deepEqual(values(), expected);
        check(!main.textContent.includes('internal-error'), 'No raw error in diagnostics');
      }
      diagnosticsReply = () => Response.json(settings);
      refresh.click();
      await until(() => !refresh.disabled && !failed() && !values().length, 'Clear on new wake');
      check(draft.every(([label, value]) => field(label).value === value) &&
        mode.querySelector('input').checked, 'GET never applies settings over a draft');
      check(!posts.length && !wifiPosts.length && !calls.includes('/api/restart') && getCount() === 6,
        'Manual refresh never saves or restarts');

      const readSnapshot = async (snapshot, fields) => {
        const before = getCount();
        diagnosticsReply = () => Response.json({ diagnostics: { ...snapshot, ...fields } });
        refresh.click();
        await until(() => !refresh.disabled && getCount() === before + 1, 'Missing wake status refresh');
        check(!failed(), 'Optional diagnostics do not break a valid snapshot');
      };
      const update = async (snapshot, fields, ...labels) => {
        await readSnapshot(snapshot, fields);
        assert.deepEqual(values(), snapshot.output_hz ? expected : []);
        check(!failed() && labels.every((label) => conversation.textContent.includes(label)),
          'Expected wake diagnostics: ' + labels.join(', '));
      };
      const empty = settings.diagnostics;
      const earlier = text('此前遇到的问题', 'Earlier issue');
      const recent = text('最近一次问题', 'Last issue');
      const unknown = text('唤醒状态不明', 'Wake status unavailable');
      await update(empty, { wake_state: 0, last_issue: 0 }, text('尚未识别', 'No wake word'));
      await update(empty, { wake_state: 1, last_issue: 0 }, text('正在连接', 'Connecting'));
      const issues = [
        'Wi-Fi', text('时间未同步', 'clock not synced'), 'DNS', text('安全连接', 'secure connection'),
        'API Key', text('额度', 'quota'), text('声纹', 'Speaker registration'), text('超时', 'Timed out'),
        text('模型', 'model'), text('发送失败', 'Send failed'), text('积压', 'backlog'),
        text('重启', 'Restart'), 'WSS',
      ];
      for (const [i, label] of issues.entries()) {
        await update(empty, { wake_state: 5, last_issue: i + 1 },
          text('未能建立', 'Could not connect'), recent, label);
      }
      await update(diagnostics, { wake_state: 1, last_issue: 3 }, recent, 'DNS');
      await update(diagnostics, { wake_state: 5, last_issue: 5 }, recent, 'API Key');
      await update(diagnostics, { wake_state: 2, last_issue: 3 }, earlier, 'DNS', text('已就绪', 'Ready for'));
      await update(diagnostics, { wake_state: 3, last_issue: 3 }, earlier, text('自动待机', 'standby automatically'));
      await update(diagnostics, { wake_state: 4, last_issue: 0 }, text('语音指令', 'voice command'));
      check(!conversation.textContent.includes(earlier), 'No stale issue after a clean wake');
      for (const fields of [{ wake_state: 2 }, { last_issue: 7 }, { wake_state: '2', last_issue: 0 },
        { wake_state: 0, last_issue: 0 }, { wake_state: 99, last_issue: 0 },
        { wake_state: 2, last_issue: -1 }, { wake_state: 2, last_issue: 14 },
        { wake_state: 2, last_issue: 'internal-error' }]) {
        await update(diagnostics, fields, unknown);
        check(!conversation.textContent.includes('internal-error') &&
          !conversation.textContent.includes(text('已就绪', 'Ready for')), 'No raw or misleading wake labels');
      }
      await update(empty, { wake_state: 2, last_issue: 0 }, unknown);
      await update(empty, { last_issue: 3 }, unknown, recent, 'DNS');
      const latest = {
        wake_state: 2, last_issue: 0, local_interrupts: 7,
        wake_cue_ms: 51, max_reply_ms: 702, max_buffer_ms: 245, max_stop_ms: 4,
      };
      const extended = [...expected.slice(0, 5), '7', ...expected.slice(5)];
      await readSnapshot(diagnostics, latest);
      assert.deepEqual(values(), [...extended, '51 ms', '702 ms', '245 ms', '4 ms']);
      const current = conversation.textContent;
      check(![text('视频模式', 'Video mode'), text('连续对话', 'Continuous conversation')]
        .some((s) => current.includes(s)), 'Conversation diagnostics have no mode label');
      for (const video_mode of [0, 1, '1', 2]) {
        await readSnapshot(diagnostics, { ...latest, video_mode });
        check(conversation.textContent === current, 'Ignore the obsolete mode field from older firmware');
      }
      check([text('云端语音打断', 'Cloud voice interruptions'), text('本地打断词触发', 'Local stop phrases'),
        text('唤醒命中', 'Wake detection'), text('首个音频包', 'first audio packet'),
        text('音频入队', 'Audio queued'), text('请求关闭功放', 'amplifier mute request'),
        text('请勿相加', 'Do not add')].every((s) => conversation.textContent.includes(s)),
        'Software intervals are labelled separately from acoustic measurements');
      await readSnapshot(diagnostics, { ...latest, wake_cue_ms: 0, max_reply_ms: 0,
        max_buffer_ms: 0, max_stop_ms: 0, local_interrupts: 0 });
      assert.deepEqual(values(), [...expected.slice(0, 5), '0', ...expected.slice(5)]);
      check(!conversation.textContent.includes(text('请勿相加', 'Do not add')),
        'Unobserved durations are hidden and a zero count is valid');
      await readSnapshot(empty, { ...latest, wake_state: 1 });
      assert.deepEqual(values(), ['51 ms']);
      check(conversation.textContent.includes(text('正在连接', 'Connecting')),
        'A local acknowledgement can precede the first connection');
      await readSnapshot(diagnostics, { ...latest, local_interrupts: -1,
        wake_cue_ms: 'internal-error', max_reply_ms: 1.5, max_buffer_ms: 4294967296, max_stop_ms: 4294967295 });
      assert.deepEqual(values(), [...expected, '4294967295 ms']);
      check(!conversation.textContent.includes('internal-error'),
        'Malformed optional fields cannot inject text or obscure valid counters');
      await update(diagnostics, { local_interrupts: null, max_stop_ms: false });
      await update(empty, {}, text('还没有就绪', 'No connection'));
      check(!conversation.textContent.includes('DNS') && !posts.length && !wifiPosts.length &&
        draft.every(([label, value]) => field(label).value === value), 'Wake refresh preserves drafts and supports legacy data');
      return;
    }
    check(!conversation, 'Hide stats when firmware omits the snapshot');
    if (scenario === 'oldServer') {
      const mode = [...main.querySelectorAll('label')]
        .find((l) => l.textContent.startsWith(text('只回应我', 'Only respond to me')));
      check(mode.querySelector('input').disabled && main.textContent.includes(text('旧版固件', 'Older firmware')),
        'No speaker filtering with older firmware');
      check(field(text('音色', 'Voice')).value === 'Tina' && !key().disabled,
        'Older firmware preserves normal settings and shows diagnostics');
      button(text('更换网络', 'Change network')).click();
      check(!button(text('扫描附近网络', 'Scan nearby networks')) &&
        !main.textContent.includes(text('目标模式', 'Target mode')), 'Legacy network form has no extended API');
      input(field(text('Wi-Fi 名称', 'Wi-Fi SSID')), 'legacy');
      button(text('仅保存 Wi-Fi', 'Save Wi-Fi only')).click();
      await until(() => calls.includes('/api/restart'), 'Legacy Wi-Fi restart');
      assert.deepEqual(wifiPosts[0].obj, { wifi_ssid: 'legacy', wifi_password: '' });
      check(!scans.length && !posts.length, 'Legacy network submission is independent of voice settings');
      return;
    }
    if (scenario === 'original') {
      check(voice().value === 'Serena' &&
        voice().selectedOptions[0].textContent.includes(text('原有音色', 'Original voice')) &&
        main.textContent.includes(text('均衡调音', 'playback EQ')), 'Original voice and EQ identified');
      chooseField(field(text('语音活动检测', 'Voice activity detection')), 'semantic_vad');
      button(text('仅保存语音设置', 'Save voice settings only')).click();
      await until(() => d.querySelector('[role=dialog]'), 'Save original voice on the same model');
      button(text('取消', 'Cancel')).click();
      check(posts.length === 1 && posts[0].obj.voice === 'Serena' && posts[0].obj.model === omni35 &&
        posts[0].obj.vad_mode === 'semantic_vad', 'An unrelated edit retains the original voice');
      chooseField(quickModel(), omni38);
      check(voice().value === 'Momo' && !values(voice()).includes('Serena') &&
        posts.length === 1 && currentModel() === omni35, 'Legacy voice is not carried to other models');
      return;
    }
    if (scenario === 'scan') {
      const scan = () => button(text('扫描附近网络', 'Scan nearby networks'));
      const ssid = field(text('Wi-Fi 名称', 'Wi-Fi SSID'));
      const password = field(text('Wi-Fi 密码', 'Wi-Fi Password'));
      check(!scans.length && !scan().disabled, 'Scanning is opt-in');
      status.qwen_state = 'ready';
      scan().click();
      await until(() => main.textContent.includes(text('会话结束后扫描', 'Scan after')), 'Session guard');
      check(scan().disabled && !scans.length, 'Recheck session before scan');
      status.qwen_state = 'unconfigured';
      d.dispatchEvent(new w.Event('visibilitychange'));
      await until(() => scan() && !scan().disabled, 'Scan available after session');
      scanReply = () => new Response('Unavailable', { status: 503 });
      scan().click();
      await until(() => main.textContent.includes(text('扫描失败', 'Scan failed')), 'Scan error');
      input(ssid, 'manual');
      input(password, 'manual-password');
      check(!button(text('仅保存 Wi-Fi', 'Save Wi-Fi only')).disabled, 'Manual setup after scan failure');
      scanReply = () => Response.json({ networks: [] });
      scan().click();
      await until(() => main.textContent.includes(text('未发现可用网络', 'No networks found')), 'Empty scan');
      const sample = { ssid: '<b>工位</b>', rssi: -47, secure: true };
      scanReply = () => Response.json({ networks: [
        null, {}, { ...sample, secure: 1 }, { ...sample, rssi: 8 }, { ...sample, ssid: '\0' },
        { ...sample, ssid: '测'.repeat(11) }, sample, { ssid: 'Open', secure: false, rssi: -55 },
      ] });
      scan().click();
      await until(() => main.textContent.includes('-47 dBm'), 'Show scanned networks');
      const nearby = field(text('附近网络', 'Nearby networks'));
      assert.deepEqual(values(nearby), ['', sample.ssid, 'Open']);
      check(!nearby.querySelector('b') && nearby.textContent.includes(text('加密', 'Secured')),
        'Untrusted network names are rendered as text');
      chooseField(nearby, sample.ssid);
      check(ssid.value === sample.ssid && !password.value && !wifiPosts.length && !posts.length,
        'Choose network without carrying the previous password or saving');
      check(scans.length === 3 && scans.every((r) => r.method === 'POST' && r.body === '{}' &&
        r.headers['Content-Type'] === 'application/json' && r.redirect === 'error') &&
        requests.every((r) => r.target.origin === w.location.origin), 'Scan contract and origin');
      return;
    }
    if (['netSta', 'netDual', 'netAp', 'dualStart'].includes(scenario)) {
      const mode = field('目标模式');
      const wifiOnly = () => button('仅保存 Wi-Fi');
      const start = () => button('保存、启用语音并重启');
      const apOnly = scenario === 'netAp';
      const dual = ['netDual', 'dualStart'].includes(scenario);
      const expected = {};
      assert.deepEqual(values(mode), ['keep', 'sta', 'apsta', 'ap']);
      check(mode.value === 'keep', 'No change to hotspot policy by default');
      chooseField(mode, dual || apOnly ? 'apsta' : 'sta');
      const ssid = field('Wi-Fi 名称');
      const password = field('Wi-Fi 密码');
      input(ssid, '路'.repeat(10) + 'a');
      input(password, 'p'.repeat(63));
      if (!apOnly) Object.assign(expected, { mode: mode.value, wifi_ssid: ssid.value, wifi_password: password.value });
      if (scenario === 'netSta') {
        check(!wifiOnly().disabled && main.textContent.includes('关闭热点'), 'Valid STA boundary');
        for (const invalid of ['a'.repeat(64), '测'.repeat(22), 'p'.repeat(12) + '\u007f']) {
          input(password, invalid);
          check(wifiOnly().disabled, 'Invalid router password');
        }
        input(password, expected.wifi_password);
        for (const invalid of ['', 'a'.repeat(32), 'name\u0001', '\ud800']) {
          input(ssid, invalid);
          check(wifiOnly().disabled, 'Invalid router name');
        }
        input(ssid, expected.wifi_ssid);
      } else {
        const ap = field('设备热点名称');
        const pass = field('设备热点密码');
        input(ap, ssid.value);
        input(pass, 'password');
        check(wifiOnly().disabled && main.textContent.includes('不能同名'), 'Reject identically named AP and STA');
        input(ap, '热'.repeat(11));
        check(wifiOnly().disabled, 'AP name limited by UTF-8 bytes');
        input(ap, '热'.repeat(10) + 'zz');
        for (const invalid of ['', 'a'.repeat(7), 'a'.repeat(64), 'abc\u0001defg']) {
          input(pass, invalid);
          check(wifiOnly().disabled, 'AP requires a valid password');
        }
        input(pass, 'password');
        check(!wifiOnly().disabled, 'AP and router complete');
        if (apOnly) {
          chooseField(mode, 'ap');
          const confirm = () => [...main.querySelectorAll('label')]
            .find((l) => l.textContent.startsWith('确认清除路由器配置')).querySelector('input');
          check(!ssid.isConnected && !password.isConnected && wifiOnly().disabled && !confirm().checked,
            'AP-only hides router credentials and requires confirmation');
          confirm().click();
          input(pass, 'new-password');
          check(!confirm().checked && wifiOnly().disabled, 'Edited AP needs new confirmation');
          confirm().click();
          input(workspace(), 'ws-test');
          input(key(), 'test-only');
          check(start().disabled && !wifiOnly() && button('仅保存语音设置').disabled,
            'AP only prevents online voice start and accidental loss of edits');
          button('撤销语音更改').click();
          check(!key().value && confirm().checked && !wifiOnly().disabled, 'Discard only the voice draft');
          Object.assign(expected, { mode: 'ap', confirm_ap_only: true });
        }
        Object.assign(expected, { ap_ssid: ap.value, ap_password: pass.value });
      }
      check(!wifiPosts.length && !posts.length && !scans.length, 'No implicit provisioning');
      if (scenario === 'dualStart') {
        input(workspace(), 'ws-test');
        input(key(), 'test-only');
        chooseField(voice(), 'Cici');
        check(!start().disabled && !wifiOnly(), 'Combined setup is available with both drafts');
        start().click();
      } else wifiOnly().click();
      await until(() => calls.includes('/api/restart'), 'Network change and restart');
      check(wifiPosts.length === 1 && wifiPosts[0].init.redirect === 'error', 'One protected Wi-Fi write');
      assert.deepEqual(wifiPosts[0].obj, expected);
      check(scenario === 'dualStart' ? posts.length === 1 && posts[0].obj.voice === 'Cici' &&
        posts[0].obj.enabled && posts[0].obj.model === omni38 : !posts.length, 'Independent or combined voice save');
      return;
    }
    if (scenario === 'migration') {
      const start = () => button(text('保存、启用语音并重启', 'Save, enable voice and restart'));
      const save = () => button(text('仅保存语音设置', 'Save voice settings only'));
      const change = () => button(text('选择 Qwen 3.8', 'Select Qwen 3.8'));
      const model = () => field(text('模型', 'Model'));
      check(model().value === omni35 && !start().disabled && save().disabled,
        'Existing 3.5 model and key remain usable');
      change().click();
      check(!posts.length && !wifiPosts.length && !calls.includes('/api/restart') &&
        model().value === omni38 && currentModel() === omni35 &&
        main.textContent.includes(text('待保存模型', 'Unsaved model')),
        'Selecting 3.8 edits only the draft');
      check(start().disabled && save().disabled, 'Generic endpoint blocks both ways of enabling 3.8');
      main.querySelector('details').open = true;
      button(text('放弃修改', 'Discard')).click();
      check(model().value === omni35 && !start().disabled, 'Invalid draft can be discarded');
      change().click();
      input(workspace(), 'ws-test');
      check(start().disabled && save().disabled && !key().value, 'New endpoint requires key re-entry');
      input(key(), 'new-test-only');
      check(!start().disabled && !save().disabled, 'Workspace and key allow migration');
      save().click();
      await until(() => d.querySelector('[role=dialog]'), 'Missing migration restart dialog');
      button(text('取消', 'Cancel')).click();
      check(posts.length === 1 && posts[0].obj.model === omni38 && posts[0].obj.voice === 'Tina' &&
        posts[0].obj.ws_url === 'wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=' + omni38,
        'Explicit save preserves the voice and targets the Beijing workspace');
      const pending = text('已保存模型（重启后生效）', 'Saved model (applies after restart)');
      check(currentModel() === omni35 && !calls.includes('/api/restart') &&
        main.textContent.includes(pending) && !main.textContent.includes(text('待保存模型', 'Unsaved model')),
        'A saved model does not replace the runtime model before restart');
      status.qwen_model = omni38;
      d.dispatchEvent(new w.Event('visibilitychange'));
      await until(() => currentModel() === omni38, 'Runtime model did not refresh');
      check(!main.textContent.includes(pending), 'Matching status clears the pending model label');
      return;
    }
    if (scenario === 'personal') {
      main.querySelector('details').open = true;
      const toggle = (name) =>
        [...main.querySelectorAll('label')].find((l) => l.textContent.startsWith(name)).querySelector('input');
      const mode = () => toggle(text('只回应我', 'Only respond to me'));
      const link = () => field(text('本人录音 HTTPS', 'Recording HTTPS'));
      const model = () => field(text('模型', 'Model'));
      const vad = () => field(text('语音活动检测', 'Voice activity detection'));
      const start = () => button(text('保存、启用语音并重启', 'Save, enable voice and restart'));
      const saveButton = () => button(text('仅保存语音设置', 'Save voice settings only'));
      const choose = (id) => chooseField(voice(), id);
      const save = async () => {
        saveButton().click();
        await until(() => d.querySelector('[role=dialog]'), 'Missing restart dialog in ' + lang);
        button(text('取消', 'Cancel')).click();
      };
      check(['千问大小姐', 'Momo', '关机', '就聊到这吧', '等一下', '停一下', '暂停',
        text('8 秒', '8 seconds'), text('3 秒', '3 seconds'),
        text('30 秒', '30 seconds'), text('云端可能仍在连接', 'cloud may still be connecting'),
        text('待机和播放时不上传', 'uploads pause in standby and during playback'), '1.28',
        '在哦', '你说', text('短提示音', 'short tone'), text('蓝色', 'light blue')]
        .every((s) => main.textContent.includes(s)), 'Wake, cue, interruptions, light and sleep guidance ' + lang);
      check(!['我在看视频', '恢复连续对话', '一问一答', 'one reply per wake']
        .some((s) => main.textContent.includes(s)), 'No retired mode instructions ' + lang);
      check(!start().disabled && voice().value === 'Tina' && vad().value === 'server_vad',
        'Existing key, voice and VAD preserved');
      check(voice().tagName === 'SELECT' && !voice().closest('details') && !quickModel().closest('details'),
        'The model and voice are quick settings');
      assert.deepEqual(values(voice()), ['Momo', 'Tina']);
      choose('Momo');
      check(voice().value === 'Momo' && !main.textContent.includes('Serena'), 'Standard voices without legacy EQ');
      mode().click();
      check(model().disabled && model().value === 'qwen-audio-3.1-realtime-flash' &&
        vad().disabled && vad().value === 'smart_turn_v2', 'Speaker model and VAD locked');
      check(link().type === 'password' && !link().value && start().disabled, 'Private link required');
      await testRecording(w, main, mode, link, text);
      check(!posts.length && !wifiPosts.length && start().disabled, 'Preparing audio never posts to device');
      check(main.textContent.includes('16 kHz') && main.textContent.includes(text('云端筛选', 'cloud filtering')),
        'Privacy and format guidance');
      for (const invalid of ['http://cdn.example.com/me.wav', 'https://127.0.0.1/a',
        'https://device.local/a', 'https://a@cdn.example.com/a', 'https://cdn.example.com/',
        'https://cdn.example.com:444/a', 'https://cdn.example.com/a#private',
        'https://cdn.example.com/%0a', 'https://cdn.example.com/' + 'x'.repeat(1024)]) {
        input(link(), invalid);
        saveButton().click();
        check(start().disabled && !posts.length, 'Reject bad reference');
      }
      const secret = 'https://cdn.example.com:443/me.wav?sig=demo%2Babc&expiry=10';
      input(link(), secret);
      check(!start().disabled && voice().value === 'xuxiaoqiao_v3.1' &&
        voice().selectedOptions[0].textContent.includes(text('徐小俏', 'Xu Xiaoqiao')) &&
        !!voice().closest('details'),
        'Audio default and signed URL');
      choose('longwan_v3.1');
      check(voice().value === 'longwan_v3.1', 'Longwan remains selectable');
      choose('longanlingxi_v3.1');
      check(voice().value === 'longanlingxi_v3.1', 'Audio preset');
      choose('xuxiaoqiao_v3.1');
      mode().click();
      check(voice().value === 'Momo' && !model().disabled, 'Restore unsaved Omni voice');
      mode().click();
      check(link().value === secret && voice().value === 'xuxiaoqiao_v3.1', 'Restore Audio draft');
      await save();
      check(posts.length === 1 && posts[0].obj.voiceprint_url === secret && !posts[0].obj.api_key &&
        posts[0].obj.voice === 'xuxiaoqiao_v3.1' && !posts[0].obj.clear_voiceprint, 'Enroll');
      check(currentModel() === omni35, 'Voiceprint changes do not replace the active Omni model');
      check(!link().value && !d.documentElement.outerHTML.includes('demo%2Babc') &&
        !JSON.stringify(w.localStorage).includes('demo%2Babc'), 'No link replay or persistence in browser');
      assert.deepEqual(values(voice()), ['xuxiaoqiao_v3.1', 'longwan_v3.1', 'longanlingxi_v3.1']);
      for (const forged of ['a'.repeat(128), 'a'.repeat(127), 'Momo']) {
        voice().add(new w.Option(forged, forged));
        choose(forged);
        check(start().disabled && saveButton().disabled, 'Reject non-preset or oversized speaker voice');
      }
      choose('longwan_v3.1');
      status.qwen_state = 'error';
      status.qwen_model = 'qwen-audio-3.1-realtime-flash';
      status.qwen_reason = 'Voiceprint verification unavailable. Check the enrollment recording and wake again';
      await save();
      check(currentModel() === status.qwen_model, 'Show the active speaker model even on error');
      check(main.textContent.includes(text('声纹验证暂不可用', 'Voiceprint verification unavailable')) &&
        main.textContent.includes(text('百炼能否读取录音', 'Model Studio can read it')),
        'Localized voiceprint recovery steps');
      check(!('voiceprint_url' in posts[1].obj) && !posts[1].obj.clear_voiceprint, 'Keep saved link');
      input(field(text('业务空间 ID', 'Workspace ID')), 'ws-other');
      input(key(), 'new-test-only');
      check(start().disabled, 'Changing host also requires a new reference');
      input(link(), secret);
      check(!start().disabled, 'Replacement unlocks save');
      button(text('放弃修改', 'Discard')).click();
      check(!link().value && !key().value && mode().checked && saveButton().disabled, 'Discard edits');
      mode().click();
      saveButton().click();
      check(start().disabled && posts.length === 2, 'Removal requires explicit confirmation');
      toggle(text('确认清除已保存的本人录音链接', 'Confirm removal')).click();
      check(start().disabled && saveButton().disabled && model().value === omni38,
        'Returning to default Omni requires its workspace');
      input(workspace(), 'ws-other');
      input(key(), 'new-test-only');
      await save();
      check(posts.length === 3 && posts[2].obj.clear_voiceprint && !posts[2].obj.voiceprint_url &&
        posts[2].obj.voice === 'Momo' && posts[2].obj.model === omni38 &&
        posts[2].obj.vad_mode === 'semantic_vad', 'Clear saved link and restore regular mode');
      check(requests.every((r) => r.target.origin === w.location.origin), 'No browser fetch of recording');
      return;
    }
    if (scenario !== 'advanced') {
      const start = () => button('保存、启用语音并重启');
      check(start().disabled && !main.querySelector('details').open, 'Key required, advanced collapsed');
      check(main.textContent.includes('麦克风') && main.textContent.includes('费用'), 'Consent notice');
      if (scenario === 'legacy') {
        input(field('模型'), omni35);
        check(field('WSS 地址').value.endsWith('?model=' + omni35), 'Manual 3.5 model remains supported');
      }
      if (provision) {
        const ssid = field('Wi-Fi 名称');
        const password = field('Wi-Fi 密码');
        input(ssid, '测'.repeat(11));
        check(button('仅保存 Wi-Fi').disabled, 'Oversized UTF-8 SSID');
        input(ssid, ' 工位 ');
        check(!button('仅保存 Wi-Fi').disabled, 'Open network allowed');
        input(password, 'short');
        check(button('仅保存 Wi-Fi').disabled, 'Short password blocked');
        input(password, ' test!{} ');
        if (scenario === 'wifi') {
          button('仅保存 Wi-Fi').click();
          await until(() => calls.includes('/api/restart'), 'Wi-Fi-only restart');
          check(wifiPosts.length === 1 && !posts.length, 'Network-only leaves voice untouched');
          return;
        }
      }
      input(key(), 'demo-val');
      if (scenario !== 'legacy') {
        check(start().disabled && !button('改用北京通用地址') && !button('选择 Qwen 3.8'),
          'No fallback to 3.5 when the workspace is missing');
        input(workspace(), 'ws-test');
      }
      check(!start().disabled, 'Quick setup available');
      if (scenario === 'retry') {
        start().click();
        await until(() => main.textContent.includes('未能确认 Wi-Fi'), 'Wi-Fi failure not shown');
        check(!posts.length && !calls.includes('/api/restart'), 'Wi-Fi failure stops flow');
        failWifi = false;
        start().click();
        await until(() => main.textContent.includes('Wi-Fi 已保存'), 'Partial save not shown');
        check(posts.length === 1 && !calls.includes('/api/restart'), 'Voice failure blocks restart');
        failVoice = false;
      }
      start().click();
      start().click();
      await until(() => calls.includes('/api/restart'), 'Missing automatic restart');
      const writes = requests.filter((r) => r.method === 'POST').map((r) => r.target.pathname);
      check(writes.filter((path) => path === '/api/restart').length === 1, 'One restart');
      check(requests.every((r) => r.target.origin === w.location.origin), 'Same HTTPS origin');
      if (provision) {
        assert.deepEqual(writes.slice(-3), ['/api/qwen-wifi', endpoint, '/api/restart']);
        assert.deepEqual(wifiPosts[0].obj, { wifi_ssid: ' 工位 ', wifi_password: ' test!{} ' });
        check(wifiPosts[0].init.redirect === 'error', 'Wi-Fi redirect blocked');
        check(field('Wi-Fi 密码').value === '', 'Password cleared');
        check(d.body.textContent.includes('热点可能暂时断开'), 'Reconnect guidance');
      } else check(!wifiPosts.length, 'Existing Wi-Fi stays unchanged');
      const requestedModel = scenario === 'legacy' ? omni35 : omni38;
      const host = scenario === 'legacy' ? 'dashscope.aliyuncs.com' : 'ws-test.cn-beijing.maas.aliyuncs.com';
      assert.deepEqual(posts.at(-1).obj, {
        enabled: true, api_key: 'demo-val', clear_api_key: false,
        ws_url: 'wss://' + host + '/api-ws/v1/realtime?model=' + requestedModel,
        model: requestedModel, voice: 'Momo', vad_mode: 'semantic_vad',
      });
      check(key().value === '' && !main.textContent.includes('已就绪'), 'No secret or false ready');
      return;
    }
    main.querySelector('details').open = true;
    const save = async () => {
      button('仅保存语音设置').click();
      await until(() => d.querySelector('[role=dialog]'), 'Restart prompt missing');
      check(
        d.querySelector('[role=dialog]').textContent.includes('保存后必须重启'),
        'Restart requirement missing',
      );
      button('取消').click();
    };
    check(main.textContent.includes('未配置 API Key'), 'Initial status');
    check(main.textContent.includes('Qwen 3.8'), 'Workspace hint');
    check(main.textContent.includes('保存的配置损坏'), 'Corrupt settings recovery');
    check(voice().value === 'Momo' && quickModel().value === omni38, 'Default voice and model');
    assert.deepEqual(values(voice()), ['Momo', 'Cici', 'Tina']);
    assert.deepEqual(values(quickModel()), [omni38, omni35, 'qwen3.5-omni-plus-realtime']);
    chooseField(field('语音活动检测'), 'server_vad');
    check(!button('仅保存语音设置').disabled && main.textContent.includes('语义过滤'), 'Standard VAD can be saved');
    chooseField(field('语音活动检测'), 'semantic_vad');
    check(key().type === 'password', 'Password field');
    check(field('语音活动检测').value === 'semantic_vad', 'Default VAD');
    check(button('仅保存语音设置').disabled, 'No changes');
    main.querySelector('input[type=checkbox]').click();
    check(button('仅保存语音设置').disabled, 'Cannot enable a generic 3.8 endpoint even without a key');
    input(key(), 'demo-val');
    for (const id of ['-ws', 'ws-', 'a'.repeat(64), 'bad.name']) {
      input(workspace(), id);
      check(button('仅保存语音设置').disabled && button('保存、启用语音并重启').disabled,
        'Invalid workspace ID blocks both actions');
    }
    const singapore = 'wss://ws-sg.ap-southeast-1.maas.aliyuncs.com/api-ws/v1/realtime';
    input(field('WSS 地址'), singapore);
    check(!button('仅保存语音设置').disabled && workspace().value === 'ws-sg', 'Singapore workspace supported');
    input(field('WSS 地址'), singapore + '?model=one&model=two');
    check(button('仅保存语音设置').disabled && button('保存、启用语音并重启').disabled,
      'A valid host with an invalid query is insufficient');
    button('放弃修改').click();
    main.querySelector('input[type=checkbox]').click();
    input(field('业务空间 ID'), 'ws-test');
    check(
      field('WSS 地址').value ===
        'wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime',
      'Workspace URL generation',
    );
    input(key(), 'demo-val');
    check(!button('仅保存语音设置').disabled, 'Changed settings');
    await save();
    check(
      posts.length === 1 &&
        posts[0].obj.enabled &&
        posts[0].obj.api_key === 'demo-val',
      'Enabled and supplied key',
    );
    check(posts[0].init.redirect === 'error', 'No redirect');
    check(posts[0].init.headers['Content-Type'] === 'application/json', 'JSON content type');
    check(
      Object.keys(posts[0].obj).length === 7 && !('recovery_required' in posts[0].obj),
      'POST excludes recovery metadata',
    );
    check(key().value === '' && key().placeholder === 'sk-****', 'Mask is placeholder only');
    check(!d.documentElement.outerHTML.includes('demo-val'), 'No key in markup');
    check(
      !JSON.stringify(w.localStorage).includes('demo-val'),
      'No key in localStorage',
    );
    check(!main.textContent.includes('保存的配置损坏'), 'Recovery finished');
    check(main.textContent.includes('未配置 API Key'), 'No false ready state before reboot');
    check(currentModel() === '暂无模型运行' && main.textContent.includes('已保存模型（重启后生效）'),
      'The fresh configuration is pending until reported by the device');
    status.qwen_state = 'ready';
    status.qwen_model = omni38;
    status.qwen_reason = '';
    d.dispatchEvent(new w.Event('visibilitychange'));
    await until(() => main.textContent.includes('已就绪'), 'Runtime status not refreshed');
    check(!main.textContent.includes('Missing API key'), 'Stale reason removed');
    check(currentModel() === omni38, 'Ready status displays the complete active model');
    chooseField(voice(), 'Cici');
    await save();
    check(posts.length === 2 && posts[1].obj.api_key === '' && posts[1].obj.voice === 'Cici',
      'Keep saved key and update voice');
    chooseField(quickModel(), 'qwen3.5-omni-plus-realtime');
    check(voice().value === 'Momo' && !values(voice()).includes('Cici') &&
      field('模型').value === quickModel().value && currentModel() === omni38 && posts.length === 2,
      'Changing models replaces an incompatible Cici draft only');
    button('放弃修改').click();
    check(quickModel().value === omni38 && voice().value === 'Cici', 'Discard restores model and voice');
    input(field('业务空间 ID'), 'ws-alternate');
    button('仅保存语音设置').click();
    await sleep(0);
    check(
      posts.length === 2 && main.textContent.includes('地址已更改'),
      'Changing endpoint requires key re-entry',
    );
    main.querySelectorAll('input[type=checkbox]')[1].click();
    input(workspace(), '');
    check(button('仅保存语音设置').disabled && main.textContent.includes('请关闭“启用实时语音”'),
      'Clearing the key still requires disabling 3.8 on a generic endpoint');
    main.querySelector('input[type=checkbox]').click();
    check(!button('仅保存语音设置').disabled && button('保存、启用语音并重启').disabled,
      'Disable and clear remain available without a workspace');
    await save();
    check(
      posts.length === 3 && !posts[2].obj.enabled && posts[2].obj.clear_api_key && posts[2].obj.api_key === '',
      'Explicit key deletion',
    );
    check(key().placeholder === '', 'No saved key after deletion');
    input(key(), 'demo-val');
    status.qwen_https = false;
    button('仅保存语音设置').click();
    await until(
      () => main.textContent.includes('HTTPS 服务不可用'),
      'Availability not checked before POST',
    );
    check(posts.length === 3 && !main.querySelector('input'), 'HTTPS loss blocks pending save');
    status.qwen_https = true;
    d.dispatchEvent(new w.Event('visibilitychange'));
    await until(
      () => main.querySelector('input[type=password]'),
      'No recovery after HTTPS returns',
    );
    check(key().value === '', 'Do not keep a key from a cancelled save');
    chooseField(voice(), 'Tina');
    button('仅保存语音设置').click();
    await until(() => d.querySelector('[role=dialog]'), 'No restart prompt after recovery');
    [...d.querySelectorAll('[role=dialog] button')]
      .find((el) => el.textContent.includes('确认重启'))
      .click();
    await until(() => calls.includes('/api/restart'), 'Restart not requested');
    check(
      requests.every(
        (r) =>
          r.target.origin === 'https://esp-claw.local' &&
          ['/api/status', endpoint, '/api/restart'].includes(r.target.pathname),
      ),
      'Dedicated view only calls device HTTPS APIs',
    );
    check(
      requests.some((r) => r.target.pathname === '/api/restart' && r.method === 'POST'),
      'Restart on HTTPS',
    );
  } finally {
    w.close();
    if (realtime) {
      check(calls.every((path) => path === '/api/status' ||
        (secure && [endpoint, '/api/qwen-wifi', '/api/qwen-wifi/scan', '/api/restart'].includes(path))),
        'Realtime build uses only supported device routes');
    }
  }
}

testApiGuard()
  .then(() => {
    if (!realtime) return test(false);
    for (const url of ['/api/capabilities', '/api/lua-modules', '/api/webim', '/api/config']) {
      check(!html.includes(url), 'Unexpected legacy API in realtime bundle: ' + url);
    }
  })
  .then(() => realtime && test(true, false, false, 'storage'))
  .then(() => realtime && test(true, true, true, 'storage', 'en'))
  .then(() => test(true))
  .then(() => test(true, false, false))
  .then(() => test(true, true, null))
  .then(() => test(true, true, false))
  .then(() => test(true, true))
  .then(() => test(true, false, true, 'status'))
  .then(() => test(true, false, true, 'start'))
  .then(() => test(true, true, true, 'new'))
  .then(() => test(true, true, true, 'retry'))
  .then(() => test(true, true, true, 'wifi'))
  .then(() => test(true, true, true, 'netSta'))
  .then(() => test(true, true, true, 'netDual'))
  .then(() => test(true, true, true, 'netAp'))
  .then(() => test(true, true, true, 'dualStart'))
  .then(() => test(true, true, true, 'scan'))
  .then(() => test(true, true, true, 'scan', 'en'))
  .then(() => test(true, true, true, 'original'))
  .then(() => test(true, true, true, 'original', 'en'))
  .then(() => test(true, true, true, 'connected'))
  .then(() => test(true, true, true, 'legacy'))
  .then(() => test(true, true, true, 'migration', 'zh-cn'))
  .then(() => test(true, true, true, 'migration', 'en'))
  .then(() => test(true, true, true, 'oldServer', 'zh-cn'))
  .then(() => test(true, true, true, 'oldServer', 'en'))
  .then(() => test(true, true, true, 'personal', 'zh-cn'))
  .then(() => test(true, true, true, 'personal', 'en'))
  .then(() => test(true, true, true, 'diagnostics', 'zh-cn'))
  .then(() => test(true, true, true, 'diagnostics', 'en'))
  .then(() => test(true, false, true, 'persona'))
  .then(() => test(true, true, false, 'persona'))
  .then(() => test(true, true, true, 'persona'))
  .then(() => test(true, true, true, 'personaLocked', 'en'))
  .then(() => test(true, true, true, 'profile'))
  .then(() => test(true, true, true, 'profile', 'en'))
  .then(() => {
    console.log((realtime ? 'Qwen realtime UI' : 'Qwen UI') + ': %d/%d checks PASS', checks, checks);
  })
  .catch((error) => {
    console.error(error.message);
    process.exitCode = 1;
  });
