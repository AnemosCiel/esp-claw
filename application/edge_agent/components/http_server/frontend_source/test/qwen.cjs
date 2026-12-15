/* Exercise the actual firmware bundle with an in-memory device. No network or board required. */
const { JSDOM } = require('jsdom');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const { gunzipSync } = require('node:zlib');
const { SourceTextModule } = require('node:vm');
const { setTimeout: sleep } = require('node:timers/promises');
const assert = require('node:assert/strict');

const html = gunzipSync(readFileSync(join(__dirname, '../dist/index.html.gz'))).toString();
const endpoint = '/api/qwen-realtime';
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
    assert.throws(() => mod.namespace.saveQwenWifi('example', 'test-only'), /HTTPS/);
    check(calls === 0, 'API guard prevents all requests over HTTP');
  } finally {
    dom.window.close();
  }
}

async function test(supported, secure = false, available = true, scenario = 'advanced') {
  const provision = ['new', 'retry', 'wifi'].includes(scenario);
  const dom = new JSDOM(html, {
    url: secure
      ? 'https://esp-claw.local/?lang=zh-cn#start'
      : 'http://esp-claw.local:8080/?lang=zh-cn#' + (['status', 'start'].includes(scenario) ? scenario : 'qwen'),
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
  let settings = {
    enabled: false,
    api_key: '',
    recovery_required: true,
    ws_url: 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime',
    model: 'qwen3.8-omni-flash-realtime',
    voice: 'Tina',
    vad_mode: 'semantic_vad',
  };
  if (scenario !== 'advanced' && scenario !== 'legacy') {
    settings.recovery_required = false;
    settings.model = 'qwen3.5-omni-flash-realtime';
    settings.ws_url = 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=' + settings.model;
    settings.vad_mode = 'server_vad';
  }
  let failWifi = scenario === 'retry';
  let failVoice = scenario === 'retry';
  const wifiPosts = [];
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
    if (url === '/api/qwen-wifi') {
      wifiPosts.push({ obj: JSON.parse(init.body), init });
      if (failWifi) return Response.json({ ok: false });
      return Response.json({ ok: true });
    }
    if (url === endpoint) {
      if (init.method === 'POST') {
        const obj = JSON.parse(init.body);
        posts.push({ obj, init });
        if (failVoice) return new Response('Invalid key', { status: 400 });
        const { clear_api_key, ...fields } = obj;
        settings = {
          ...fields,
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
    if (scenario === 'status' || scenario === 'start') {
      await until(() => d.body.textContent.includes('配置 Wi-Fi 和语音对话'), 'No setup link');
      check([...d.querySelectorAll('a')].some((a) =>
        a.href === 'https://esp-claw.local/?lang=zh-cn#qwen' && a.textContent.includes('配置 Wi-Fi')),
        'First page links to HTTPS on the same device');
      check(!calls.includes(endpoint), 'No voice settings on the HTTP first page');
      return;
    }
    await until(
      () => d.querySelector('main')?.textContent.includes('未配置 API Key'),
      'Qwen status not visible',
    );
    if (!secure || !available) {
      const main = d.querySelector('main');
      check(
        !main.querySelector('input, select, form, textarea'),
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
    const field = (label) =>
      d.getElementById(
        [...main.querySelectorAll('label')].find((el) => el.textContent.startsWith(label)).htmlFor,
      );
    const button = (label) =>
      [...d.querySelectorAll('button')].find((el) => el.textContent.includes(label));
    const key = () => field('DashScope API Key');
    if (scenario !== 'advanced') {
      const start = () => button('保存、启用语音并重启');
      check(start().disabled && !main.querySelector('details').open, 'Key required, advanced collapsed');
      check(main.textContent.includes('麦克风') && main.textContent.includes('费用'), 'Consent notice');
      if (scenario === 'legacy') {
        button('改用北京通用地址').click();
        check(field('WSS 地址').value.endsWith('?model=qwen3.5-omni-flash-realtime'), 'Switch old default');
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
      input(key(), 'only-test-placeholder');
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
      assert.deepEqual(posts.at(-1).obj, {
        enabled: true, api_key: 'only-test-placeholder', clear_api_key: false,
        ws_url: 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.5-omni-flash-realtime',
        model: 'qwen3.5-omni-flash-realtime', voice: 'Tina', vad_mode: 'server_vad',
      });
      check(key().value === '' && !main.textContent.includes('已就绪'), 'No secret or false ready');
      return;
    }
    main.querySelector('details').open = true;
    const save = async () => {
      button('保存本页').click();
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
    check(field('音色').value === 'Tina', 'Default voice');
    check(key().type === 'password', 'Password field');
    check(field('语音活动检测').value === 'semantic_vad', 'Default VAD');
    check(button('保存本页').disabled, 'No changes');
    main.querySelector('input[type=checkbox]').click();
    input(field('业务空间 ID'), 'ws-test');
    check(
      field('WSS 地址').value ===
        'wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime',
      'Workspace URL generation',
    );
    input(key(), 'only-test-placeholder');
    check(!button('保存本页').disabled, 'Changed settings');
    await save();
    check(
      posts.length === 1 &&
        posts[0].obj.enabled &&
        posts[0].obj.api_key === 'only-test-placeholder',
      'Enabled and supplied key',
    );
    check(posts[0].init.redirect === 'error', 'No redirect');
    check(posts[0].init.headers['Content-Type'] === 'application/json', 'JSON content type');
    check(
      Object.keys(posts[0].obj).length === 7 && !('recovery_required' in posts[0].obj),
      'POST excludes recovery metadata',
    );
    check(key().value === '' && key().placeholder === 'sk-****', 'Mask is placeholder only');
    check(!d.documentElement.outerHTML.includes('only-test-placeholder'), 'No key in markup');
    check(
      !JSON.stringify(w.localStorage).includes('only-test-placeholder'),
      'No key in localStorage',
    );
    check(!main.textContent.includes('保存的配置损坏'), 'Recovery finished');
    check(main.textContent.includes('未配置 API Key'), 'No false ready state before reboot');
    status.qwen_state = 'ready';
    status.qwen_reason = '';
    d.dispatchEvent(new w.Event('visibilitychange'));
    await until(() => main.textContent.includes('已就绪'), 'Runtime status not refreshed');
    check(!main.textContent.includes('Missing API key'), 'Stale reason removed');
    input(field('音色'), 'other-voice');
    await save();
    check(posts.length === 2 && posts[1].obj.api_key === '', 'Keep saved key');
    input(field('业务空间 ID'), 'ws-alternate');
    button('保存本页').click();
    await sleep(0);
    check(
      posts.length === 2 && main.textContent.includes('地址已更改'),
      'Changing endpoint requires key re-entry',
    );
    main.querySelectorAll('input[type=checkbox]')[1].click();
    await save();
    check(
      posts.length === 3 && posts[2].obj.clear_api_key && posts[2].obj.api_key === '',
      'Explicit key deletion',
    );
    check(key().placeholder === '', 'No saved key after deletion');
    input(key(), 'only-test-placeholder');
    status.qwen_https = false;
    button('保存本页').click();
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
    input(field('音色'), 'new-voice');
    button('保存本页').click();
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
  }
}

testApiGuard()
  .then(() => test(false))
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
  .then(() => test(true, true, true, 'connected'))
  .then(() => test(true, true, true, 'legacy'))
  .then(() => {
    console.log('Qwen UI: %d/%d checks PASS', checks, checks);
  })
  .catch((error) => {
    console.error(error.message);
    process.exitCode = 1;
  });
