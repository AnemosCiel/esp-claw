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
const volumePath = '/api/qwen/volume';
const probePath = '/api/qwen/test-connection';
const wakeWord = '大小姐';
const endpoint = '/api/qwen-realtime';
const omni38 = 'qwen3.8-omni-flash-realtime';
const unsupportedModel = 'unsupported-test-model';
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
    const mod = new SourceTextModule(code, {
      context: dom.getInternalVMContext(),
      initializeImportMeta(meta) { meta.env = { MODE: realtime ? 'realtime' : 'production' }; },
    });
    await mod.link(() => {});
    await mod.evaluate();
    assert.throws(() => mod.namespace.fetchQwenSettings(), /HTTPS/);
    assert.throws(() => mod.namespace.testQwenConnection(undefined, { api_key: 'test-only' }), /HTTPS/);
    assert.throws(
      () => mod.namespace.saveQwenSettings({ api_key: 'test-only' }, false),
      /HTTPS/,
    );
    assert.throws(() => mod.namespace.saveQwenWifi({ wifi_ssid: 'example', wifi_password: 'test-only' }), /HTTPS/);
    assert.throws(() => mod.namespace.scanQwenWifi(), /HTTPS/);
    assert.throws(() => mod.namespace.postQwenProfile({ op: 'read' }), /HTTPS/);
    assert.throws(() => mod.namespace.requestVolume(undefined), /HTTPS/);
    assert.throws(() => mod.namespace.requestVolume(undefined, { level: 40 }), /HTTPS/);
    check(calls === 0, 'API guard prevents all requests over HTTP');
  } finally {
    dom.window.close();
  }
}

async function testProfiles(w, main, input, text, status) {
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
  let active = 1, revision = realtime ? '0' : 0, failure = 0, allow = false, confirmations = 0;
  let forgedRevision;
  let soul = 'private-soul';
  let styles = { Momo: '', Cici: '', Tina: '' };
  const empty = { relation: '', care: '', memory1: '', memory2: '', memory3: '', memory4: '' };
  if (realtime) for (let i = 5; i <= 10; i++) empty['memory' + i] = '';
  let nextReply;
  const people = [{ ...empty }, { ...empty, relation: 'private-one' }, { ...empty }, { ...empty }];
  w.confirm = () => { confirmations++; return allow; };
  w.fetch = async (url, init) => {
    if (new URL(url, w.location.href).pathname !== '/api/qwen/profile') return originalFetch(url, init);
    const body = JSON.parse(init.body);
    requests.push(body);
    check(url === 'https://esp-claw.local/api/qwen/profile' && init.method === 'POST' &&
      init.cache === 'no-store' && init.redirect === 'error' && init.headers['Content-Type'] === 'application/json',
      'Profiles stay on the device HTTPS origin and bypass caches');
    if (nextReply) {
      const reply = nextReply;
      nextReply = undefined;
      return reply(body, init);
    }
    if (failure) return new Response('private-error', { status: failure });
    const slot = body.slot ?? active;
    if (body.op === 'save') {
      const { revision: rev, sourceSlot, activate, slot: target, soul: shared, styles: changes, op, ...person } = body;
      check(realtime ? sourceSlot === target && typeof rev === 'string' : !('sourceSlot' in body),
        'Bind each write to the loaded slot and preserve the legacy wire format');
      if (styles) assert.deepEqual(Object.keys(changes).sort(), ['Cici', 'Momo', 'Tina']);
      else check(!('styles' in body), 'Older firmware receives no style fields');
      check(rev === revision && Object.keys(person).sort().join() === Object.keys(empty).sort().join(),
        'Save only the selected profile and its expected revision');
      if (!target) assert.deepEqual(person, empty);
      if (realtime && status.qwen_state === 'ready' &&
          (activate || Object.keys(empty).some((key) => person[key] !== people[target][key]))) {
        return new Response('private-error', { status: 409 });
      }
      styles = changes;
      people[target] = person;
      soul = shared;
      if (activate) active = slot;
      const next = BigInt(revision) + 1n;
      revision = realtime ? String(next) : Number(next);
    }
    return Response.json({ slot, active, revision: forgedRevision ?? revision, soul, styles, ...people[slot] });
  };
  check(card && !controls().length, 'Closed card contains no profile fields');
  toggle();
  await until(() => controls().length === (realtime ? 14 : 8), 'Profile did not load');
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
  check(active === 1 && BigInt(revision) === 0n, 'Viewing a profile does not activate or write it');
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
  if (realtime) {
    check(!card.textContent.includes('四条') && card.textContent.includes('128'), 'Explain ten full-size records');
    input(entry('memory10'), 'tea');
    check(save().disabled, 'Detect duplicates across the first and last memory');
    input(entry('memory10'), '🍵'.repeat(32) + 'a');
    check(save().disabled && card.textContent.includes('129 / 128'), 'Count UTF-8, including surrogate pairs');
    input(entry('memory10'), '🍵'.repeat(32));
    check(!save().disabled && card.textContent.includes('128 / 128'), 'Accept exactly 32 four-byte characters');
  }
  failure = 503;
  save().click();
  await until(() => notice()?.includes(text('设备正忙', 'Device busy')), 'Missing busy notice');
  check(entry('relation').value === 'private-two' && !card.textContent.includes('private-error'),
    'Retry keeps edits and hides server error bodies');
  failure = 0;
  save().click();
  await until(() => BigInt(revision) === 1n && save().disabled, 'Independent save did not finish');
  assert.deepEqual(styles, { Momo: '', Cici: 'private-gentle', Tina: 'private-energy' });
  check(active === 1 && people[2].care === 'listen first' && people[2].relation === 'private-two',
    'Saving an inactive profile keeps the active profile and separate care preference');
  allow = false;
  entry('memory1').closest('.qc-profile-entry').querySelector('button').click();
  save().click();
  check(BigInt(revision) === 1n && !save().disabled && people[2].memory1 === 'tea', 'Deletion needs confirmation');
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
  if (realtime) {
    check(people[2].memory10 === '🍵'.repeat(32), 'Other edits preserve the last item');
    entry('memory10').closest('.qc-profile-entry').querySelector('button').click();
    save().click();
    await until(() => !people[2].memory10 && save().disabled, 'Clear memory 10');
    check(people[2].memory2 === 'other', 'Clearing the last memory leaves earlier items untouched');
    let release, aborted;
    nextReply = (_, init) => new Promise((resolve) => {
      aborted = init.signal;
      release = () => resolve(Response.json({ slot: 1, active, revision, soul, styles, ...people[1] }));
    });
    tab(1);
    await until(() => release, 'Missing deferred read');
    toggle();
    toggle();
    await until(() => entry('relation')?.value === 'private-two', 'Read the active slot on reopen');
    release();
    await sleep(20);
    check(aborted.aborted && entry('relation').value === 'private-two', 'Ignore late replies after closing');
    nextReply = () => Response.json({ slot: 1, active, revision, soul, styles, ...people[1] });
    tab(3);
    await until(() => notice().includes(text('无法确认档案内容', 'Could not verify')), 'Reject reply from wrong slot');
    check(entry('relation').value === 'private-two', 'Bad switch preserves previous loaded slot');
    nextReply = () => Response.json({ slot: 3, active, revision: '0', soul, styles, ...people[3] });
    tab(3);
    await until(() => notice().includes(text('无法确认档案内容', 'Could not verify')), 'Reject a regressed revision');
    check(entry('relation').value === 'private-two', 'A stale read cannot roll the editor back');
    tab(3);
    await until(() => activate() && !entry('relation').value, 'Read third slot');
    for (let i = 1; i <= 10; i++) input(entry('memory' + i), '记录 ' + i);
    save().click();
    await until(() => people[3].memory10 === '记录 10' && save().disabled, 'Write all ten fields to slot three');
    check(active === 2 && people[2].memory2 === 'other' && people[1].memory1 === '', 'Slot three stays isolated');
  }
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
  if (!realtime) {
    styles = undefined;
    toggle();
    await until(() => controls().length === 1 && entry('soul'), 'Older firmware omits style editing');
    input(entry('soul'), 'updated');
    save().click();
    await until(() => soul === 'updated' && save().disabled, 'Save profiles on firmware without styles');
    toggle();
  }
  const saved = () => notice()?.includes(text('已保存，下次唤醒生效', 'Saved. Changes apply'));
  const rejected = () => notice()?.includes(text('无法确认档案内容', 'Could not verify the profile'));
  if (realtime) {
    const previous = status.qwen_state;
    status.qwen_state = 'ready';
    active = 2;
    toggle();
    await until(() => entry('relation')?.value === 'private-two', 'Open the active profile during speech');
    check(card.textContent.includes(text('对话中只能保存共同底色和音色的表达补充', 'save only shared personality and voice notes')) &&
      card.textContent.includes(text('关系、陪伴、记忆或切换档案', 'relationship, emotional support or memory edits')),
    'Explain the active and idle save boundaries');
    const original = { ...people[2] };
    input(entry('soul'), 'shared during speech');
    input(entry('Tina'), 'style during speech');
    save().click();
    check(card.querySelector('fieldset').disabled && card.querySelector('[aria-expanded]').disabled,
      'Lock editing and collapse while an active save is pending');
    await until(saved, 'Shared and voice notes can be saved for the next wake during speech');
    check(soul === 'shared during speech' && styles.Tina === 'style during speech' &&
      styles.Cici === 'private-gentle' && active === 2 && !requests.at(-1).activate,
    'Active edits preserve other voices and the selected slot');
    assert.deepEqual(people[2], original);
    const committed = revision;
    const conflict = () => notice()?.includes(text('待机后重新读取档案', 'reload the profile and try again when the device is idle'));
    for (const key of Object.keys(empty)) {
      input(entry('soul'), 'unsaved shared');
      input(entry(key), 'unsaved personal');
      save().click();
      await until(conflict, 'Reject a mixed active write to ' + key);
      check(save().disabled && entry('soul').value === 'unsaved shared' && entry(key).value === 'unsaved personal' &&
        !card.textContent.includes('private-error') && revision === committed && soul === 'shared during speech',
      'Keep both drafts and require a reload after rejection of ' + key);
      assert.deepEqual(people[2], original);
      tab(2);
      await until(() => entry(key).value === original[key] && !notice(), 'Reload after conflict on ' + key);
    }
    tab(1);
    await until(() => activate() && entry('relation').value === 'private-one', 'Read an inactive slot during speech');
    activate().click();
    await until(conflict, 'Reject an active switch without other edits');
    check(activate().disabled && active === 2 && revision === committed, 'A rejected switch cannot alter the active profile');
    status.qwen_state = 'sleeping';
    tab(1);
    await until(() => !activate().disabled && !notice(), 'Reload the slot when idle');
    activate().click();
    await until(() => saved() && active === 1, 'The switch may be retried when idle');
    toggle();
    status.qwen_state = previous;
  }
  const limit = realtime ? 128 : 96;
  const exact = '一'.repeat(32) + 'a'.repeat(limit - 96);
  active = 1;
  revision = realtime ? '4294967295' : 0xfffffffe;
  people[1].memory1 = 'b'.repeat(realtime ? 97 : 96);
  people[1].memory4 = exact;
  toggle();
  await until(() => entry('memory4')?.value === exact, 'Read the maximum UTF-8 memory size');
  input(entry('memory1'), exact + 'x');
  check(save().disabled && card.textContent.includes((limit + 1) + ' / ' + limit), 'Reject one extra byte');
  input(entry('memory1'), exact.replace('一', '二'));
  check(!save().disabled, 'Allow a distinct full-size memory');
  save().click();
  await until(saved, 'Save through the uint32 boundary');
  check(revision === (realtime ? '4294967296' : 0xffffffff), 'Match the firmware revision encoding');
  toggle();
  if (realtime) {
    revision = '18446744073709551614';
    toggle();
    await until(() => entry('memory4')?.value === exact, 'Read a revision above Number.MAX_SAFE_INTEGER');
    input(entry('memory2'), 'new memory');
    save().click();
    await until(saved, 'Save up to UINT64_MAX');
    check(requests.at(-1).revision === '18446744073709551614' && revision === '18446744073709551615',
      'Round-trip high revisions without numerical conversion');
    toggle();
  }
  const rejectRead = async () => {
    toggle();
    await until(rejected, 'Malformed profile was accepted');
    check(!controls().length, 'Invalid reply never populates the editor');
    toggle();
  };
  people[1].memory4 = exact + 'x';
  await rejectRead();
  people[1].memory4 = exact;
  for (revision of [-1, 1.5, 4294967296, ...(realtime ? [0, 1, 4294967295, '00', ''] : ['4294967295']), '04294967296', '+4294967296', '4294967296e0',
    '18446744073709551616', ...(realtime ? [] : ['4294967296'])]) await rejectRead();
  revision = realtime ? '8' : 8;
  if (realtime) {
    active = 0;
    people[0].memory10 = 'unexpected';
    await rejectRead();
    people[0].memory10 = '';
    active = 1;
    delete people[1].memory10;
    await rejectRead();
    people[1].memory10 = '';
    nextReply = () => Response.json({ slot: 1, active, revision, soul, ...people[1] });
    await rejectRead();
  }
  toggle();
  await until(() => entry('memory4')?.value === exact, 'Reload a valid profile');
  input(entry('memory3'), 'retain draft');
  forgedRevision = realtime ? '10' : 10;
  save().click();
  await until(rejected, 'Reject a forged save revision');
  check(entry('memory3').value === 'retain draft' && !save().disabled, 'Unconfirmed saves keep the draft');
  toggle();
  forgedRevision = undefined;
  failure = 404;
  toggle();
  await until(() => notice()?.includes(text('当前固件不支持', 'does not support')), 'Explain unsupported firmware');
  check(!controls().length, 'Read failure cannot create a blank editable profile');
}

async function testVolume(w, main, input, respond, requests) {
  const panel = main.querySelector('.qc-volume');
  const slider = panel.querySelector('input[type=range]');
  const [mute, refresh] = panel.querySelectorAll('button');
  const status = () => panel.querySelector('[role=status]').textContent;
  const calls = () => requests.filter((r) => r.target.pathname === volumePath);
  const level = () => panel.querySelector('strong').textContent;
  await until(() => level() === '100%' && status().includes('当前音量尚未确认保存'), 'Show unsaved device defaults');
  await sleep(750);
  check(calls().length === 1 && !slider.disabled && !mute.disabled && !refresh.disabled,
    'A fresh device has no pending write and needs no automatic GET');
  refresh.click();
  await until(() => !refresh.disabled && status().includes('当前音量尚未确认保存'), 'Manual read of unsaved defaults');
  await sleep(750);
  check(calls().length === 2 && calls().every((call) => call.method === 'GET') && !status().includes('等待保存'),
    'Manual GET does not start persistence polling');
  check(slider.min === '0' &&
    slider.max === '100' && slider.step === '1' && slider.getAttribute('aria-labelledby') &&
    mute.getAttribute('aria-pressed') === 'false', 'Accessible range and independent mute state');
  const writes = [];
  let release;
  let reads = 0;
  respond((init) => {
    if (init.method !== 'POST') {
      reads++;
      return Response.json({ level: 100, muted: true, saved: reads > 1 });
    }
    writes.push(JSON.parse(init.body));
    if (writes.length === 1) return new Promise((resolve) => {
      release = () => resolve(Response.json({ level: 0, muted: false, saved: false }));
    });
    return Response.json({ level: 100, muted: true, saved: false });
  });
  input(slider, '0');
  await until(() => release, 'Missing zero level POST');
  input(slider, '30');
  input(slider, '100');
  mute.click();
  check(level() === '100%' && slider.value === '100' && mute.getAttribute('aria-pressed') === 'true' &&
    refresh.disabled && writes.length === 1, 'Show the newest edits without concurrent writes');
  release();
  await until(() => writes.length === 2 && status().includes('等待保存'), 'No merged follow-up');
  assert.deepEqual(writes, [{ level: 0 }, { level: 100, muted: true }]);
  check(level() === '100%' && !reads && !status().includes('并保存'), 'Old ACK cannot move the slider or confirm storage');
  await until(() => reads === 1, 'Read back after the device debounce interval');
  check(status().includes('等待保存'), 'An unsaved readback is not success');
  await until(() => reads === 2 && status().includes('并保存'), 'Confirm durable state by GET');
  respond((init) => {
    if (init.method === 'POST') {
      writes.push(JSON.parse(init.body));
      return Response.json({ level: 100, muted: false, saved: true });
    }
    return Response.json({ level: 22, muted: true, saved: true });
  });
  mute.click();
  await until(() => status().includes('等待保存'), 'Verify even an immediate saved ACK');
  assert.deepEqual(writes.at(-1), { muted: false });
  await until(() => status().includes('已变化'), 'An external adjustment supersedes the previous target');
  check(level() === '22%' && mute.getAttribute('aria-pressed') === 'true', 'Use actual readback on conflict');
  respond((init) => init.method === 'POST' ? Response.json({ level: 41, muted: true, saved: false }) :
    new Response('private-error', { status: 503 }));
  input(slider, '41');
  await until(() => status().includes('回读失败'), 'Report readback failure separately');
  check(level() === '41%' && !panel.textContent.includes('private-error'), 'Keep last applied level on failed verification');
  respond(() => Response.json({ level: 56, muted: true, saved: true }));
  input(slider, '55');
  await until(() => status().includes('无法确认'), 'Reject wrong ACK level');
  check(slider.disabled && mute.disabled && !refresh.disabled && level() === '—', 'Unknown state requires refresh');
  for (const reply of [new Response('private-error', { status: 500 }), Response.json({ level: 101, muted: false, saved: true }),
    Response.json({ level: 1.5, muted: true, saved: true }), Response.json({ level: 45, muted: 0, saved: true }),
    Response.json({ level: 45, muted: false, saved: 'true' })]) {
    respond(() => reply);
    refresh.click();
    await until(() => !refresh.disabled, 'Refresh completion');
    check(slider.disabled && status().includes('无法确认'), 'Invalid readback cannot enable writes');
  }
  respond(() => Response.json({ level: 45, muted: false, saved: true }));
  refresh.click();
  await until(() => !slider.disabled && level() === '45%', 'Recover by explicit refresh');
  let rejectWrite;
  respond(() => new Promise((resolve) => {
    rejectWrite = () => resolve(new Response('private-error', { status: 503 }));
  }));
  mute.click();
  await until(() => rejectWrite, 'Start a delayed mute write');
  input(slider, '12');
  const before = calls().length;
  rejectWrite();
  await until(() => slider.disabled, 'POST failure is visible');
  check(calls().length === before, 'Do not mask a failed mute with an unrelated queued level');
  check(!panel.textContent.includes('private-error') && !status().includes('并保存') &&
    requests.every((r) => r.method !== 'POST' || r.target.pathname === volumePath) && w.location.hash === '#qwen',
    'No settings save, restart, error body or navigation for runtime changes');
  let late, signal;
  respond((init) => new Promise((resolve) => {
    signal = init.signal;
    late = () => resolve(Response.json({ level: 7, muted: true, saved: true }));
  }));
  refresh.click();
  await until(() => late, 'Start a delayed refresh');
  main.querySelector('.qc-open-persona').click();
  await until(() => !main.querySelector('.qc-volume'), 'Remove runtime controls on navigation');
  respond(() => Response.json({ level: 88, muted: false, saved: true }));
  main.querySelector('.qc-back-setup').click();
  await until(() => main.querySelector('.qc-volume strong')?.textContent === '88%', 'Refresh the remounted controls');
  late();
  await sleep(20);
  check(signal.aborted && main.querySelector('.qc-volume strong').textContent === '88%',
    'Late readback after navigation cannot update the new panel');
}

async function test(supported, secure = false, available = true, scenario = 'advanced', lang = 'zh-cn') {
  const text = (zh, en) => lang === 'en' ? en : zh;
  const provision = ['new', 'retry', 'wifi', 'netSta', 'netDual', 'netAp', 'scan', 'dualStart'].includes(scenario);
  const sleeping = ['voices', 'migration', 'original', 'disableOld', 'hot', 'probe'].includes(scenario);
  const direct = scenario === 'persona';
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
  if (scenario === 'volume') {
    status.qwen_state = 'ready';
    status.qwen_reason = '';
  }
  let settings = {
    enabled: false,
    api_key: '',
    recovery_required: true,
    ws_url: 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime',
    model: omni38,
    voice: scenario === 'original' ? 'unsupported-voice' : sleeping || scenario === 'oldServer' ? 'Tina' : 'Momo',
    vad_mode: 'semantic_vad',
  };
  if (scenario !== 'advanced') {
    settings.recovery_required = false;
    if (scenario === 'migration' || scenario === 'oldServer') settings.model = unsupportedModel;
    const host = sleeping && settings.model === omni38 ? 'ws-test.cn-beijing.maas.aliyuncs.com' : 'dashscope.aliyuncs.com';
    settings.ws_url = 'wss://' + host + '/api-ws/v1/realtime?model=' + settings.model;
    if (scenario === 'disableOld') settings.ws_url = 'wss://ws-sg.ap-southeast-1.maas.aliyuncs.com/api-ws/v1/realtime?model=' + omni38;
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
    status.qwen_state = 'error';
    status.qwen_reason = 'Audio I/O or AEC initialization failed';
  }
  if (sleeping) {
    settings.api_key = 'sk-****';
    settings.enabled = true;
    status.qwen_model = settings.model;
    status.qwen_state = 'sleeping';
    status.qwen_reason = 'Say ' + wakeWord + ' to start';
  }
  const runtime = scenario === 'hot' || scenario === 'probe';
  if (runtime) {
    Object.assign(settings, {
      running_voice: settings.voice, running_vad_mode: settings.vad_mode,
      running_idle_seconds: 15, restart_required: false, wake_pending: false, persona_pending: false,
    });
  }
  let failVoice = scenario === 'retry';
  const wifiPosts = [];
  const scans = [];
  let scanReply;
  const calls = [];
  const posts = [];
  const requests = [];
  const probes = [];
  let probeReply = () => Response.json({ result: 'ok' });
  let volumeReply = () => Response.json(scenario === 'volume'
    ? { level: 100, muted: false, saved: false }
    : { level: 61, muted: false, saved: true });
  w.fetch = async (resource, init = {}) => {
    const target = new URL(resource, w.location.href);
    const url = target.pathname;
    requests.push({ target, method: init.method || 'GET' });
    calls.push(url);
    if (url === probePath) {
      check(realtime && secure && available && target.href === w.location.origin + probePath &&
        init.method === 'POST' && init.cache === 'no-store' && init.redirect === 'error' &&
        init.headers['Content-Type'] === 'application/json' && init.signal,
        'Test only uses the dedicated device HTTPS route with a bounded request');
      probes.push({ obj: JSON.parse(init.body), init });
      return probeReply(init);
    }
    if (url === volumePath) {
      check(realtime && secure && available && target.origin === w.location.origin &&
        init.cache === 'no-store' && init.redirect === 'error', 'Volume stays on the dedicated HTTPS origin');
      return volumeReply(init);
    }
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
        const { clear_api_key, ...fields } = obj;
        settings = {
          ...(runtime ? {
            running_default_city: settings.running_default_city ?? '',
            running_custom_voice: settings.running_custom_voice ?? '',
            running_voice: settings.running_voice, running_vad_mode: settings.running_vad_mode,
            running_idle_seconds: settings.running_idle_seconds, persona_pending: settings.persona_pending,
            restart_required: !!(obj.api_key || clear_api_key || !obj.enabled || obj.ws_url !== settings.ws_url),
            wake_pending: obj.default_city !== (settings.running_default_city ?? '') ||
              obj.custom_voice !== (settings.running_custom_voice ?? '') ||
              obj.voice !== settings.running_voice || obj.vad_mode !== settings.running_vad_mode ||
              obj.idle_seconds !== settings.running_idle_seconds,
          } : {}),
          ...fields,
          ws_url: obj.ws_url.split('?')[0] + '?model=' + obj.model,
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
        d.querySelector('h1').textContent.includes(wakeWord) &&
        !d.querySelector('main input,main select,main textarea,main details,aside,.qc-status,.qc-grid') &&
        !d.querySelector('main').textContent.includes('DashScope API Key') &&
        !requests.some((r) => r.method === 'POST'), 'Secure direct entry only displays the voice cards and closed editor');
      check(cards.every((card) => !card.disabled), 'All three voice cards available');
      d.querySelector('.qc-back-setup').click();
      await until(() => d.querySelector('main input[type=password]'), 'Return from direct entry did not load setup');
      check(w.location.hash === '#qwen' && !d.querySelector('.qc-profile,.qc-voice-card') &&
        !requests.some((r) => r.method === 'POST'), 'Return to setup without writing settings or profiles');
      return;
    }
    await until(
      () => d.querySelector('main')?.textContent.includes(sleeping
        ? text('等待唤醒 · ', 'Waiting for wake word · ') + wakeWord
        : scenario === 'volume' ? '已就绪' : scenario === 'oldServer' ? status.qwen_reason : text('未配置 API Key', 'API key not configured')),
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
    const endpointField = () => field(text('模型地址', 'Model endpoint'));
    const hostName = 'ws-test.cn-beijing.maas.aliyuncs.com';
    const canonical = 'wss://' + hostName + '/api-ws/v1/realtime?model=' + omni38;
    const voice = () => field(text('音色', 'Voice'));
    const values = (select) => [...select.options].map((o) => o.value);
    const currentModel = () => [...main.querySelectorAll('span')]
      .find((el) => el.textContent === text('当前运行模型', 'Current runtime model'))
      ?.parentElement.querySelector('code')?.textContent;
    check(currentModel() === (sleeping ? settings.model : scenario === 'oldServer'
      ? text('设备未上报', 'Not reported by device') : text('暂无模型运行', 'No model running')),
      'Runtime model comes only from status in ' + scenario);
    check(!endpointField().closest('details') && !main.textContent.includes('dashscope.aliyuncs.com') &&
      main.textContent.includes(text('业务空间 ID', 'Workspace ID')) === realtime,
      'One endpoint field, with workspace ID support only on the dedicated page');
    check(!calls.includes('/api/qwen/profile'), 'No profile request before explicit expansion');
    if (scenario === 'hot') {
      const idle = field(text('普通回答后待机时长', 'Standby after a reply'));
      const vad = field(text('语音活动检测', 'Voice activity detection'));
      const save = () => button(text('仅保存语音设置', 'Save voice settings only'));
      const quick = () => button(text('保存，下次唤醒生效', 'Save for next wake'));
      const snapshot = () => main.querySelector('.qc-runtime').textContent;
      const pending = text('已保存 · 下次唤醒', 'Saved · Next wake');
      const persona = text('已保存人设', 'Saved persona');
      assert.deepEqual(values(idle), ['10', '15', '30']);
      check(idle.value === '15' && quick().disabled && save().disabled &&
        snapshot().includes('Tina') && snapshot().includes('server_vad') && !snapshot().includes(pending),
        'Legacy settings default to 15 seconds with the reported runtime shown separately');
      check(main.textContent.includes(text('内置音色 Momo、Cici、Tina 会回应“你说”',
        'built-in voices Momo, Cici and Tina reply “你说”')) &&
        main.textContent.includes(text('复刻音色则播放 80 ms 短提示音', 'A cloned voice uses a short 80 ms tone')),
        'Explain the built-in and cloned interruption cues separately');
      const custom = () => field(text('百炼复刻音色 ID', 'Model Studio voice ID'));
      const shortId = 'aB-1_23z';
      const longId = 'Z' + 'a'.repeat(254) + '0';
      check(custom().value === '', 'Legacy settings show an empty ID');
      for (const bad of ['abcdefg', longId + '1', '1abcdefg', '_abcdefg', '-abcdefg', 'abcdefg-',
        'abcdefg_', 'abcdef g', 'abcdef"g', 'abc中文def', 'abc\tdefg', shortId + '\n', ' ' + shortId, shortId + ' ']) {
        input(custom(), bad);
        check(custom().value === bad && quick().disabled && save().disabled && !posts.length,
          'Reject invalid voice ID without trimming or truncating');
      }
      input(custom(), shortId);
      check(!save().disabled && !quick().disabled, 'Accept a mixed eight-character ID');
      input(custom(), longId);
      quick().click();
      await until(() => snapshot().includes(longId) && snapshot().includes(pending) && save().disabled,
        'Saved ID should appear in the next-wake snapshot');
      check(posts.at(-1).obj.custom_voice === longId && posts.at(-1).obj.voice === 'Tina' &&
        !snapshot().split(pending)[0].includes(longId), 'Preserve base style and active session');
      const wake = async (id) => {
        Object.assign(settings, { running_custom_voice: id, wake_pending: false });
        button(text('刷新运行值', 'Refresh runtime')).click();
        await until(() => !snapshot().includes(pending), 'Wake must apply the saved ID');
      };
      await wake(longId);
      check(snapshot().includes(longId) && snapshot().includes('Tina'), 'Show active ID and base style');
      button(text('清空复刻音色 ID', 'Clear voice ID')).click();
      save().click();
      await until(() => snapshot().includes(pending) && save().disabled, 'Clearing ID should be pending');
      check(posts.at(-1).obj.custom_voice === '' && snapshot().split(pending)[0].includes(longId) &&
        !snapshot().split(pending)[1].includes(longId), 'Clear ID explicitly without changing the current voice');
      await wake('');
      check(!snapshot().includes(longId) && snapshot().includes('Tina'), 'Restore built-in voice after wake');
      const city = () => field(text('默认天气城市', 'Default weather city'));
      check(city().value === '' && main.textContent.includes('Open-Meteo') &&
        snapshot().includes(text('按 IP 定位', 'IP location')), 'Use IP when no city was saved');
      const longest = '杭'.repeat(21);
      for (const bad of [longest + 'A', 'https://example.org', '杭州&x=y', '沪\n市', '杭\t州', '%0A', '\ud800']) {
        input(city(), bad);
        check(quick().disabled && save().disabled, 'Reject invalid or oversized weather city');
      }
      input(city(), '  São Paulo  ');
      check(!quick().disabled, 'Allow spaces and international city names');
      input(city(), '　' + longest + '  ');
      quick().click();
      await until(() => snapshot().includes(pending) && save().disabled, 'City pending until wake');
      check(posts.at(-1).obj.default_city === longest && city().value === longest &&
        !snapshot().split(pending)[0].includes(longest) && snapshot().split(pending)[1].includes(longest),
        'Trim the saved city without changing the active session');
      settings.running_default_city = longest;
      await wake('');
      input(city(), '');
      save().click();
      await until(() => snapshot().includes(pending) && save().disabled, 'Clear city pending until wake');
      check(posts.at(-1).obj.default_city === '' && snapshot().split(pending)[0].includes(longest) &&
        snapshot().split(pending)[1].includes(text('按 IP 定位', 'IP location')), 'Clear city explicitly');
      settings.running_default_city = '';
      await wake('');
      const voicePosts = posts.length;
      chooseField(voice(), 'Cici');
      chooseField(vad, 'semantic_vad');
      for (const forged of ['0', '8', '16', '1e1', '10.5', 'NaN', '030']) {
        idle.add(new w.Option(forged, forged));
        chooseField(idle, forged);
        check(save().disabled && quick().disabled && posts.length === voicePosts, 'Reject non-preset standby time ' + forged);
      }
      for (const seconds of [10, 30, 15]) {
        chooseField(idle, String(seconds));
        const count = posts.length;
        (seconds === 10 ? quick() : save()).click();
        await until(() => posts.length > count && save().disabled && snapshot().includes(pending),
          'Hot save did not return a pending snapshot');
        assert.deepEqual(posts.at(-1).obj, {
          enabled: true, api_key: '', clear_api_key: false, ws_url: canonical, model: omni38,
          voice: 'Cici', vad_mode: 'semantic_vad', idle_seconds: seconds, custom_voice: '', default_city: '',
        });
        check(!d.querySelector('[role=dialog]') && !calls.includes('/api/restart') &&
          snapshot().includes('Tina') && snapshot().includes('Cici') &&
          snapshot().includes('semantic_vad') && snapshot().includes(String(seconds)),
          'Both save actions preserve the running session until wake');
      }
      settings.persona_pending = true;
      const refresh = () => button(text('刷新运行值', 'Refresh runtime'));
      refresh().click();
      await until(() => snapshot().includes(persona), 'Pending persona missing');
      chooseField(voice(), 'Momo');
      Object.assign(settings, { running_voice: settings.voice, running_vad_mode: settings.vad_mode,
        running_idle_seconds: settings.idle_seconds, wake_pending: false, persona_pending: false });
      refresh().click();
      await until(() => !snapshot().includes(persona), 'Stale persona after wake');
      check(!snapshot().includes('Tina') && !snapshot().includes(pending) && snapshot().includes('Cici') &&
        voice().value === 'Momo' && !save().disabled, 'Refresh shows applied values and preserves edits');
      let confirmations = 0;
      let proceed = false;
      w.confirm = () => { confirmations++; return proceed; };
      input(custom(), shortId);
      input(endpointField(), 'ws-test');
      save().click();
      await until(() => snapshot().includes(shortId) && save()?.disabled, 'Equivalent workspace should save');
      check(!confirmations, 'Same host in another form requires no confirmation');
      const beforeChange = posts.length;
      input(endpointField(), 'ws-another');
      input(key(), 'new-secret');
      save().click();
      check(confirmations === 1 && posts.length === beforeChange && custom().value === shortId &&
        key().value === 'new-secret' && endpointField().value === 'ws-another', 'Cancel preserves draft');
      proceed = true;
      save().click();
      await until(() => d.querySelector('[role=dialog]'), 'Key changes still require a restart');
      check(confirmations === 2 && posts.at(-1).obj.custom_voice === shortId,
        'Confirmed workspace change retains the typed voice ID');
      check(snapshot().includes(text('待重启生效', 'require a restart')) && !calls.includes('/api/restart'),
        'Restart remains explicit for saved credentials');
      return;
    }
    if (scenario === 'probe') {
      const testButton = () => main.querySelector('.qc-probe button');
      const note = () => main.querySelector('.qc-probe [role=status]').textContent;
      const run = async (reply, label) => {
        const count = probes.length;
        probeReply = reply;
        testButton().click();
        testButton().click();
        await until(() => !testButton().disabled && note().includes(label), 'Missing probe result ' + label);
        check(probes.length === count + 1 && !posts.length && !calls.includes('/api/restart'),
          'A repeated click sends one probe and never saves or restarts');
      };
      check(testButton().textContent.includes(text('测试连接', 'Test connection')) && !probes.length,
        'Probe is opt-in on HTTPS');
      const success = text('连接成功', 'Connected and authenticated');
      const failure = text('超时', 'timed out');
      await run(() => Response.json({ result: 'ok' }), success);
      assert.deepEqual(probes[0].obj, {});
      input(key(), 'draft-for-saved-host');
      input(endpointField(), 'ws-new');
      check(!key().value && testButton().disabled && !note(), 'Host change requires a new key and clears stale results');
      for (const bad of ['workspace-id', 'ws-evil.xyz', 'wss://user:pw@' + hostName, canonical + '&leak=1']) {
        input(endpointField(), bad);
        input(key(), 'fake-secret');
        testButton().click();
        check(testButton().disabled && probes.length === 1, 'Invalid address cannot be probed');
      }
      input(endpointField(), ' ws-new ');
      input(key(), 'fake-secret');
      check(main.textContent.includes(canonical.replace('ws-test', 'ws-new')), 'Show the completed, trusted WSS URL');
      for (const [result, expected] of [
        ['ok', success], ['busy', text('正忙', 'busy')], ['network', failure], ['dns', text('域名解析', 'DNS')],
        ['tls', text('安全连接', 'TLS')], ['auth', text('鉴权失败', 'Authentication failed')],
        ['quota', text('额度', 'quota')], ['invalid', text('地址或密钥无效', 'Check the endpoint')],
        ['constructor', failure], ['__proto__', failure], ['fake-secret', failure], [['ok'], failure],
      ]) {
        await run(() => Response.json({ result, error: 'cloud-private' }), expected);
        assert.deepEqual(probes.at(-1).obj, { ws_url: canonical.replace('ws-test', 'ws-new'), api_key: 'fake-secret' });
      }
      await run(() => new Response('cloud-private', { status: 401 }), failure);
      await run(() => { throw new Error('cloud-private'); }, failure);
      check(!['cloud-private', 'fake-secret'].some((secret) =>
        d.documentElement.outerHTML.includes(secret) || JSON.stringify(w.localStorage).includes(secret)),
      'No credentials or untrusted errors in markup or persistent storage');
      const timer = w.setTimeout;
      let deadline;
      w.setTimeout = (callback, ms, ...args) => {
        if (ms === 6000) { deadline = ms; return timer(callback, 10, ...args); }
        return timer(callback, ms, ...args);
      };
      await run(({ signal }) => new Promise((_, reject) => {
        signal.addEventListener('abort', () => reject(new Error('cloud-private')));
      }), failure);
      w.setTimeout = timer;
      check(deadline === 6000 && probes.at(-1).init.signal.aborted, 'Probe aborts at six seconds');
      let release;
      probeReply = () => new Promise((resolve) => { release = resolve; });
      testButton().click();
      await until(() => release, 'Delayed probe missing');
      input(key(), 'different-secret');
      release(Response.json({ result: 'ok' }));
      await sleep(0);
      check(!note() && probes.at(-1).init.signal.aborted, 'Late success cannot validate an edited draft');
      return;
    }
    if (scenario === 'volume') {
      check(main.textContent.includes('已就绪'), 'Runtime audio controls are available during a conversation');
      await testVolume(w, main, input, (reply) => { volumeReply = reply; }, requests);
      return;
    }
    if (scenario === 'profile') {
      const card = (id) => main.querySelector('.qc-voice-card[data-voice="' + id + '"]');
      const open = async () => {
        main.querySelector('.qc-open-persona').click();
        await until(() => w.location.hash === '#persona' && card('Tina'), 'Persona navigation failed');
      };
      check(!main.querySelector('.qc-profile, .qc-voice-card') && main.querySelector('h1').textContent.includes(wakeWord),
        'Setup contains only a link to the separate persona page');
      input(key(), 'setup-draft');
      await open();
      const selection = () => main.querySelector('.qc-persona-actions strong').textContent.trim();
      check(selection() === text('已保存 · Momo', 'Saved · Momo') &&
        main.querySelector('.qc-persona-apply').textContent.trim() === text('选用并返回配网', 'Select and return to setup'),
        'Show a matching saved voice once and explain the return action');
      check(!main.querySelector('input,select,textarea,.qc-status') && !main.textContent.includes('setup-draft') &&
        !card('Cici').disabled && card('Momo').getAttribute('aria-pressed') === 'true',
        'Hide setup fields and allow all standard voices');
      card('Tina').click();
      check(card('Tina').getAttribute('aria-pressed') === 'true' && card('Momo').dataset.saved === 'true' &&
        selection() === text('已保存 · Momo　已选 · Tina', 'Saved · Momo　Selected · Tina'),
        'Separate selected voice from saved voice');
      main.querySelector('.qc-persona-apply').click();
      await until(() => w.location.hash === '#qwen' && main.querySelector('input[type=password]'), 'Transfer failed');
      check(voice().value === 'Tina' && main.textContent.includes(omni38) && key().value === 'setup-draft' &&
        !requests.some((r) => r.method === 'POST'), 'Transfer changes only the draft voice');
      w.history.back();
      await until(() => card('Tina')?.getAttribute('aria-pressed') === 'true', 'Back did not restore persona');
      w.history.forward();
      await until(() => main.querySelector('.qc-open-persona'), 'Forward did not restore setup');
      await open();
      check(!card('Cici').disabled && !requests.some((r) => r.method === 'POST'),
        'Switching routes never opens profiles or saves drafts');
      await testProfiles(w, main, input, text, status);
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
      const draft = [
        ['DashScope API Key', 'demo-val'],
        [text('Wi-Fi 名称', 'Wi-Fi SSID'), 'demo-network'],
        [text('Wi-Fi 密码', 'Wi-Fi Password'), 'demo-only'],
        [text('音色', 'Voice'), 'Tina'],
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
      check(draft.every(([label, value]) => field(label).value === value), 'GET never applies settings over a draft');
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
        'API Key', text('额度', 'quota'), undefined, text('超时', 'Timed out'),
        text('模型', 'model'), text('发送失败', 'Send failed'), text('积压', 'backlog'),
        text('重启', 'Restart'), 'WSS',
      ];
      for (const [i, label] of issues.entries()) {
        if (!label) continue;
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
        text('唤醒到首段语音提交播放', 'Wake detection → first speech submitted for playback'),
        text('首个音频包', 'first audio packet'),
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
        'Show the timing reported by older firmware during connection');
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
      check(voice().value === 'Momo' && !values(voice()).includes('unsupported-voice'),
        'Unknown voice is replaced with the default preset');
      chooseField(field(text('语音活动检测', 'Voice activity detection')), 'semantic_vad');
      button(text('仅保存语音设置', 'Save voice settings only')).click();
      await until(() => d.querySelector('[role=dialog]'), 'Save default voice');
      button(text('取消', 'Cancel')).click();
      check(posts.length === 1 && posts[0].obj.voice === 'Momo' && posts[0].obj.model === omni38 &&
        posts[0].obj.vad_mode === 'semantic_vad', 'Only supported voices can be submitted');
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
          input(endpointField(), hostName);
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
        input(endpointField(), hostName);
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
    if (scenario === 'disableOld') {
      const previous = settings.ws_url;
      check(!endpointField().value && !key().placeholder && button('保存、启用语音并重启').disabled,
        'Non-Beijing endpoints require a new address and key');
      main.querySelector('input[type=checkbox]').click();
      button('仅保存语音设置').click();
      await until(() => d.querySelector('[role=dialog]'), 'Disable old configuration without a new endpoint');
      check(posts.length === 1 && !posts[0].obj.enabled && !posts[0].obj.api_key && posts[0].obj.ws_url === previous,
        'Disabling preserves the old inactive endpoint without sending a key');
      return;
    }
    if (scenario === 'migration') {
      const start = () => button(text('保存、启用语音并重启', 'Save, enable voice and restart'));
      const save = () => button(text('仅保存语音设置', 'Save voice settings only'));
      check(!endpointField().value && !key().placeholder, 'Old endpoint and key are not suggested');
      check(!posts.length && !wifiPosts.length && !calls.includes('/api/restart') &&
        main.textContent.includes(omni38) && currentModel() === unsupportedModel &&
        main.textContent.includes(text('待保存模型', 'Unsaved model')),
        'Old settings migrate in the draft only');
      check(start().disabled && save().disabled, 'Generic endpoint blocks both ways of enabling 3.8');
      main.querySelector('details').open = true;
      input(endpointField(), hostName);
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
      check(currentModel() === unsupportedModel && !calls.includes('/api/restart') &&
        main.textContent.includes(pending) && !main.textContent.includes(text('待保存模型', 'Unsaved model')),
        'A saved model does not replace the runtime model before restart');
      status.qwen_model = omni38;
      d.dispatchEvent(new w.Event('visibilitychange'));
      await until(() => currentModel() === omni38, 'Runtime model did not refresh');
      check(!main.textContent.includes(pending), 'Matching status clears the pending model label');
      return;
    }
    if (scenario === 'voices') {
      main.querySelector('details').open = true;
      const vad = () => field(text('语音活动检测', 'Voice activity detection'));
      const start = () => button(text('保存、启用语音并重启', 'Save, enable voice and restart'));
      const saveButton = () => button(text('仅保存语音设置', 'Save voice settings only'));
      const choose = (id) => chooseField(voice(), id);
      check([wakeWord, 'Momo', '关机', '就聊到这吧', '等一下', '停一下', '暂停',
        text('8 秒', '8 seconds'), ...(realtime ? [text('15 秒', '15 seconds'), '没叫你'] : [text('3 秒', '3 seconds')]),
        text('30 秒', '30 seconds'), text('可以直接提问', 'ask your question right away'),
        text('待机和播放时不上传', 'uploads pause in standby and during playback'), '1.28',
        text('当前音色自然回应', 'responds naturally in the selected voice'),
        '你说', text('短提示音', 'short tone'), text('蓝色', 'light blue')]
        .every((s) => main.textContent.includes(s)), 'Wake, cue, interruptions, light and sleep guidance ' + lang);
      check(!['在哦', '我在看视频', '恢复连续对话', '一问一答', 'one reply per wake']
        .some((s) => main.textContent.includes(s)), 'No retired mode instructions ' + lang);
      check(!start().disabled && voice().value === 'Tina' && vad().value === 'server_vad',
        'Existing key, voice and VAD preserved');
      check(voice().tagName === 'SELECT' && !voice().closest('details'),
        'The model and voice are quick settings');
      assert.deepEqual(values(voice()), ['Momo', 'Cici', 'Tina']);
      choose('Momo');
      check(voice().value === 'Momo' && main.textContent.includes(omni38),
        'Fixed model and standard voices');
      assert.deepEqual(values(vad()).sort(), ['semantic_vad', 'server_vad']);
      for (const forged of ['a'.repeat(128), 'unknown']) {
        voice().add(new w.Option(forged, forged));
        choose(forged);
        check(start().disabled && saveButton().disabled, 'Reject non-preset voices');
      }
      return;
    }
    if (scenario !== 'advanced') {
      const start = () => button('保存、启用语音并重启');
      check(start().disabled && !main.querySelector('details').open, 'Key required, advanced collapsed');
      check(main.textContent.includes('麦克风') && main.textContent.includes('费用'), 'Consent notice');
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
      check(start().disabled && !button('改用北京通用地址') && !button('选择 Qwen 3.8'),
        'No fallback when the workspace is missing');
      input(endpointField(), hostName);
      if (scenario === 'legacy') input(endpointField(), canonical);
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
      const requestedModel = omni38;
      const host = 'ws-test.cn-beijing.maas.aliyuncs.com';
      assert.deepEqual(posts.at(-1).obj, {
        enabled: true, api_key: 'demo-val', clear_api_key: false,
        ws_url: 'wss://' + host + '/api-ws/v1/realtime?model=' + requestedModel,
        model: requestedModel, voice: 'Momo', vad_mode: 'semantic_vad',
        ...(realtime ? { idle_seconds: 15, custom_voice: '', default_city: '' } : {}),
      });
      check(key().value === '' && !main.textContent.includes('已就绪'), 'No secret or false ready');
      return;
    }
    main.querySelector('details').open = true;
    const save = async () => {
      button('仅保存语音设置').click();
      await until(() => d.querySelector('[role=dialog]'), 'Restart prompt missing');
      check(
        d.querySelector('[role=dialog]').textContent.includes(realtime ? '密钥变更需重启' : '保存后必须重启'),
        'Restart requirement missing',
      );
      button('取消').click();
    };
    check(main.textContent.includes('未配置 API Key'), 'Initial status');
    check(main.textContent.includes('Qwen 3.8'), 'Workspace hint');
    check(main.textContent.includes('保存的配置损坏'), 'Corrupt settings recovery');
    check(voice().value === 'Momo' && main.textContent.includes(omni38), 'Default voice and model');
    assert.deepEqual(values(voice()), ['Momo', 'Cici', 'Tina']);
    check(!main.textContent.includes(unsupportedModel), 'No editable or retired models');
    chooseField(field('语音活动检测'), 'server_vad');
    check(!button('仅保存语音设置').disabled && main.textContent.includes('语义过滤'), 'Standard VAD can be saved');
    chooseField(field('语音活动检测'), 'semantic_vad');
    check(key().type === 'password', 'Password field');
    check(field('语音活动检测').value === 'semantic_vad', 'Default VAD');
    check(button('仅保存语音设置').disabled, 'No changes');
    main.querySelector('input[type=checkbox]').click();
    check(button('仅保存语音设置').disabled, 'Cannot enable a generic 3.8 endpoint even without a key');
    input(key(), 'demo-val');
    const path = '/api-ws/v1/realtime';
    const bj = 'wss://' + hostName;
    for (const bad of [
      ...(realtime ? ['-ws', 'ws-', 'a'.repeat(64), 'workspace-id', 'WS-TRIAL', 'bad.name'] : ['ws-test']),
      'dashscope.aliyuncs.com', 'wss://dashscope.aliyuncs.com' + path,
      'wss://ws-sg.ap-southeast-1.maas.aliyuncs.com' + path, 'wss://custom.invalid' + path,
      ...['-ws', 'ws-', 'a'.repeat(64), 'bad.name', 'WorkspaceId', 'workspace-id', 'your-workspace-id',
        'yourworkspaceid', 'workspace', 'trial', 'example', 'ws-example', 'your-workspaceid', 'your-workspace',
        'workspace-id-here', 'ws-trial'].map((id) => id + '.cn-beijing.maas.aliyuncs.com'),
      'https://' + hostName, 'wss://user:pass@' + hostName, bj + ':443', bj + '/bad-path', bj + '/#fragment',
      canonical + '&extra=1', canonical + '?model=' + omni38, canonical + '#test',
      bj + path + '?model=' + unsupportedModel, bj + '?api_key=test', hostName + '.example.org',
    ]) {
      input(endpointField(), bad);
      check(button('仅保存语音设置').disabled && button('保存、启用语音并重启').disabled,
        'Invalid model endpoint blocks both actions: ' + bad);
    }
    for (const good of [...(realtime ? ['ws-test'] : []), hostName, bj, bj + path, bj + '?model=' + omni38, canonical]) {
      input(endpointField(), good);
      check(!button('仅保存语音设置').disabled && !button('保存、启用语音并重启').disabled,
        'Valid Beijing endpoint: ' + good);
    }
    button('放弃修改').click();
    main.querySelector('input[type=checkbox]').click();
    input(endpointField(), hostName);
    input(key(), 'demo-val');
    check(!button('仅保存语音设置').disabled, 'Changed settings');
    await save();
    check(
      posts.length === 1 &&
        posts[0].obj.enabled && posts[0].obj.ws_url === canonical && endpointField().value === canonical &&
        posts[0].obj.api_key === 'demo-val',
      'Enabled and supplied key',
    );
    check(posts[0].init.redirect === 'error', 'No redirect');
    check(posts[0].init.headers['Content-Type'] === 'application/json', 'JSON content type');
    check(
      Object.keys(posts[0].obj).length === (realtime ? 10 : 7) && !('recovery_required' in posts[0].obj),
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
    input(endpointField(), hostName);
    chooseField(voice(), 'Cici');
    await save();
    check(posts.length === 2 && posts[1].obj.api_key === '' && posts[1].obj.voice === 'Cici',
      'Keep saved key and update voice');
    chooseField(voice(), 'Tina');
    button('放弃修改').click();
    check(main.textContent.includes(omni38) && voice().value === 'Cici', 'Discard restores model and voice');
    input(key(), 'draft-for-saved-host');
    input(endpointField(), 'ws-alternate.cn-beijing.maas.aliyuncs.com');
    check(!key().value && !key().placeholder && button('仅保存语音设置').disabled,
      'A host change invalidates a typed key as well as the saved key');
    button('仅保存语音设置').click();
    await sleep(0);
    check(
      posts.length === 2 && main.textContent.includes('地址已更改'),
      'Changing endpoint requires key re-entry',
    );
    main.querySelectorAll('input[type=checkbox]')[1].click();
    input(endpointField(), '');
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
    input(endpointField(), hostName);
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
          ['/api/status', endpoint, '/api/restart', ...(realtime ? [volumePath] : [])].includes(r.target.pathname),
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
        (secure && [endpoint, volumePath, probePath, '/api/qwen-wifi', '/api/qwen-wifi/scan', '/api/restart'].includes(path))),
        'Realtime build uses only supported device routes');
    }
  }
}

testApiGuard()
  .then(() => {
    if (!realtime) {
      check(!html.includes(volumePath) && !html.includes(probePath) && !html.includes('idle_seconds') && !html.includes('custom_voice') &&
          !html.includes('default_city') && !html.includes('Open-Meteo') &&
          !html.includes('千问大小姐') && !html.includes('memory10') && !html.includes('sourceSlot:'),
        'Legacy bundle excludes dedicated APIs and profile extensions');
      return test(false);
    }
    check(html.includes('“大小姐”') && html.includes('· 大小姐') && !html.includes('千问大小姐'),
      'Dedicated bundle uses only the three-syllable wake instructions');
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
  .then(() => test(true, true, true, 'disableOld'))
  .then(() => test(true, true, true, 'migration', 'zh-cn'))
  .then(() => test(true, true, true, 'migration', 'en'))
  .then(() => test(true, true, true, 'oldServer', 'zh-cn'))
  .then(() => test(true, true, true, 'oldServer', 'en'))
  .then(() => test(true, true, true, 'voices', 'zh-cn'))
  .then(() => test(true, true, true, 'voices', 'en'))
  .then(() => test(true, true, true, 'diagnostics', 'zh-cn'))
  .then(() => test(true, true, true, 'diagnostics', 'en'))
  .then(() => test(true, false, true, 'persona'))
  .then(() => test(true, true, false, 'persona'))
  .then(() => test(true, true, true, 'persona'))
  .then(() => test(true, true, true, 'persona', 'en'))
  .then(() => realtime && test(true, true, true, 'volume'))
  .then(() => realtime && test(true, true, true, 'hot'))
  .then(() => realtime && test(true, true, true, 'hot', 'en'))
  .then(() => realtime && test(true, true, true, 'probe'))
  .then(() => realtime && test(true, true, true, 'probe', 'en'))
  .then(() => test(true, true, true, 'profile'))
  .then(() => test(true, true, true, 'profile', 'en'))
  .then(() => {
    console.log((realtime ? 'Qwen realtime UI' : 'Qwen UI') + ': %d/%d checks PASS', checks, checks);
  })
  .catch((error) => {
    console.error(error.message);
    process.exitCode = 1;
  });
