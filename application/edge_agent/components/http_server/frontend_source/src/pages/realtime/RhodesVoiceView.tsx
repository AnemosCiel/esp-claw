import { batch, createEffect, createMemo, createSignal, on, onCleanup, onMount, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import {
  fetchQwenSettings,
  saveQwenSettings,
  testQwenConnection,
  type QwenResponse,
  type QwenSettings,
} from '../../api/client';
import { RestartConfirmModal } from '../../components/system/RestartConfirmModal';
import { Banner } from '../../components/ui/Banner';
import { Button } from '../../components/ui/Button';
import { TextArea, TextInput } from '../../components/ui/FormField';
import { currentLocale, t } from '../../i18n';
import { appStatus, configGeneration, deviceConnected, reloadStatus } from '../../state/config';
import { useDirtyTracker } from '../../state/dirty';
import { QwenVolume } from '../QwenVolume';
import { VoiceRadarCanvas } from './RhodesCanvasVisuals';
import { RhodesProfileCard } from './RhodesProfileCard';
import { RhodesVoiceCards } from './RhodesVoiceCards';

const LOCKED_MODEL = 'qwen3.8-omni-flash-realtime';
const LOCKED_VAD: QwenSettings['vad_mode'] = 'semantic_vad';
const LOCKED_IDLE = 15;

const realtimePath = '/api-ws/v1/realtime';
const modelQuery = '?model=' + LOCKED_MODEL;
const placeholders = new Set([
  'workspaceid',
  'workspace-id',
  'your-workspace-id',
  'yourworkspaceid',
  'workspace',
  'trial',
  'example',
  'ws-example',
  'your-workspaceid',
  'your-workspace',
  'workspace-id-here',
  'ws-trial',
]);

export function modelEndpoint(input: string) {
  if (/^[a-zA-Z0-9-]{1,63}$/.test(input)) {
    input += '.cn-beijing.maas.aliyuncs.com';
  }
  const match =
    /^(wss:\/\/)?(([a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)\.cn-beijing\.maas\.aliyuncs\.com)(.*)$/.exec(
      input,
    );
  if (!match || !match[3] || placeholders.has(match[3].toLowerCase())) return '';
  const tail = match[4];
  if (tail && (!match[1] || ![realtimePath, modelQuery, realtimePath + modelQuery].includes(tail))) return '';
  return 'wss://' + match[2] + realtimePath + modelQuery;
}

function inactiveEndpoint(savedUrl: string) {
  const previous =
    /^wss:\/\/(dashscope(?:-intl)?\.aliyuncs\.com|[a-zA-Z0-9-]{1,63}\.ap-southeast-1\.maas\.aliyuncs\.com)\/api-ws\/v1\/realtime(?:\?model=[a-zA-Z0-9._-]+)?$/.exec(
      savedUrl,
    );
  return 'wss://' + (previous?.[1] || 'dashscope.aliyuncs.com') + realtimePath + modelQuery;
}

export const validCustomVoice = (id: string) =>
  id === '' || /^[A-Za-z][A-Za-z0-9_-]{6,254}[A-Za-z0-9]$/.test(id);

export const validDefaultCity = (city: string) =>
  !/[\x00-\x1f\x7f-\x9f\u2028\u2029\ud800-\udfff:/?#\[\]@!$&*+;=%\\"<>]/u.test(city) &&
  new TextEncoder().encode(city.trim()).length <= 63;

const probeMessages = {
  ok: ['连接成功，已通过鉴权。', 'Connected and authenticated.'],
  busy: ['语音服务正忙，请在待机后重试。', 'Voice service is busy. Try again in standby.'],
  network: ['连接失败或超时，请检查网络。', 'Connection failed or timed out. Check your network.'],
  dns: ['域名解析失败，请检查网络与地址。', 'DNS lookup failed. Check the network and address.'],
  tls: ['安全连接失败，请检查设备时间与证书。', 'TLS failed. Check the device clock and certificate.'],
  auth: ['鉴权失败，请检查 API Key 和业务空间。', 'Authentication failed. Check the API key and workspace.'],
  quota: ['额度不足，请检查百炼账户。', 'Check the available quota in Model Studio.'],
  invalid: ['地址或密钥无效，请检查后重试。', 'Check the endpoint and key, then try again.'],
};
type ProbeResult = keyof typeof probeMessages;

const stateLabels = {
  disabled: 'qwenDisabled',
  unconfigured: 'qwenMissing',
  connecting: 'qwenConnecting',
  ready: 'qwenReady',
  error: 'qwenError',
  standby: 'qwenStandby',
  sleeping: 'qwenSleeping',
} as const;

const stateCodes: Record<string, string> = {
  disabled: 'OFFLINE · 停用',
  unconfigured: 'SETUP · 待配置',
  connecting: 'LINKING · 连接中',
  ready: 'ACTIVE · 对话中',
  error: 'FAULT · 异常',
  standby: 'STANDBY · 待机',
  sleeping: 'SLEEPING · 待机',
};

const selectable = (voice: string) => ['Momo', 'Cici', 'Tina'].includes(voice);

export const RhodesVoiceView: Component<{
  persona: boolean;
  onRestartRequest: (wifiChange?: boolean) => void;
  onPersonaMeta?: (meta: { revision: string; active: number } | undefined) => void;
}> = (props) => {
  const zh = () => currentLocale() === 'zh-cn';
  const generation = configGeneration();
  const secure = window.location.protocol === 'https:';
  const available = () => secure && !!appStatus()?.qwen_state && appStatus()?.qwen_https === true;
  const voiceState = () => appStatus()?.qwen_state ?? 'standby';

  const [saved, setSaved] = createSignal<QwenResponse>();
  const [snapshot, setSnapshot] = createSignal<QwenResponse>();
  const [form, setForm] = createStore<QwenSettings>({
    enabled: true,
    api_key: '',
    ws_url: '',
    model: LOCKED_MODEL,
    voice: 'Momo',
    custom_voice: '',
    default_city: '',
    vad_mode: LOCKED_VAD,
    idle_seconds: LOCKED_IDLE,
  });
  const [clearKey, setClearKey] = createSignal(false);
  const [credOpen, setCredOpen] = createSignal(false);
  const [voiceMode, setVoiceMode] = createSignal<'builtin' | 'custom'>('builtin');
  const [lastCustomId, setLastCustomId] = createSignal('');
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal('');
  const [saveNotice, setSaveNotice] = createSignal('');
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const [profileDirty, setProfileDirty] = createSignal(false);
  const [profileSaving, setProfileSaving] = createSignal(false);

  // Connection probe state
  const [testing, setTesting] = createSignal(false);
  const [probeResult, setProbeResult] = createSignal<ProbeResult>();
  const [refreshing, setRefreshing] = createSignal(false);
  const [refreshFailed, setRefreshFailed] = createSignal(false);

  let probeCtrl: AbortController | undefined;
  let mounted = true;
  onCleanup(() => {
    mounted = false;
    probeCtrl?.abort();
  });

  const draftFor = (res: QwenResponse): QwenSettings => ({
    enabled: res.enabled,
    api_key: '',
    ws_url: modelEndpoint(res.ws_url),
    model: LOCKED_MODEL,
    voice: selectable(res.voice) ? res.voice : 'Momo',
    custom_voice: res.custom_voice ?? '',
    default_city: res.default_city ?? '',
    vad_mode: LOCKED_VAD,
    idle_seconds: LOCKED_IDLE,
  });

  const endpoint = () => modelEndpoint(form.ws_url);
  const invalidAddress = () => !!form.ws_url && !endpoint();
  const changedHost = () => endpoint() !== modelEndpoint(saved()?.ws_url ?? '');
  const needsKey = () => !!saved()?.api_key && changedHost() && !clearKey() && !form.api_key;
  const hasSavedCreds = () => !!saved()?.api_key && !!modelEndpoint(saved()?.ws_url ?? '');

  // Auto-derive enabled: valid workspace + key (typed or saved) enables voice automatically; clearing key disables.
  const derivedEnabled = () => !clearKey() && !!endpoint() && !!(form.api_key || (!changedHost() && saved()?.api_key));

  const dirty = createMemo(() => {
    const base = saved();
    if (!base) return false;
    const initial = draftFor(base);
    return (
      clearKey() ||
      !!form.api_key ||
      form.ws_url !== initial.ws_url ||
      form.voice !== initial.voice ||
      (form.custom_voice ?? '') !== (initial.custom_voice ?? '') ||
      (form.default_city ?? '') !== (initial.default_city ?? '') ||
      base.model !== LOCKED_MODEL ||
      base.vad_mode !== LOCKED_VAD ||
      (base.idle_seconds ?? 15) !== LOCKED_IDLE ||
      derivedEnabled() !== base.enabled
    );
  });

  useDirtyTracker('qwen', () => dirty() || profileDirty());

  const apply = (settings: QwenResponse) =>
    batch(() => {
      setSaved(settings);
      setSnapshot(settings);
      setForm(draftFor(settings));
      const cv = settings.custom_voice ?? '';
      if (cv) {
        setLastCustomId(cv);
        try {
          window.localStorage.setItem('rh_last_custom_voice', cv);
        } catch {
          // Ignore storage quota / privacy mode errors.
        }
        setVoiceMode('custom');
      } else {
        try {
          const cached = window.localStorage.getItem('rh_last_custom_voice') || '';
          if (cached && !lastCustomId()) setLastCustomId(cached);
        } catch {
          // Ignore storage errors.
        }
        setVoiceMode('builtin');
      }
      setClearKey(false);
      setError('');
      setRefreshFailed(false);
      // Auto-expand credentials drawer when not yet configured or recovery needed.
      if (!settings.api_key || !modelEndpoint(settings.ws_url) || settings.recovery_required) {
        setCredOpen(true);
      } else {
        setCredOpen(false);
      }
    });

  const switchVoiceMode = (mode: 'builtin' | 'custom') => {
    setVoiceMode(mode);
    setSaveNotice('');
    if (mode === 'builtin') {
      if (form.custom_voice) {
        setLastCustomId(form.custom_voice);
        try {
          window.localStorage.setItem('rh_last_custom_voice', form.custom_voice);
        } catch {
          // Ignore storage errors.
        }
      }
      setForm('custom_voice', '');
    } else if (!form.custom_voice && lastCustomId()) {
      setForm('custom_voice', lastCustomId());
    }
  };

  const shortVoiceTag = (id?: string) => {
    if (!id) return '';
    const lower = id.toLowerCase();
    const tail = id.length > 10 ? '…' + id.slice(-6) : id;
    if (lower.includes('hajimi')) return `哈基米 (${tail})`;
    const m = /^qwen-omni-vc-([a-z0-9_-]{2,20})-voice-/i.exec(id);
    return m ? `${m[1]} (${tail})` : tail;
  };

  const load = async () => {
    if (!available()) return;
    setBusy(true);
    setError('');
    try {
      const settings = await fetchQwenSettings();
      if (mounted && generation === configGeneration()) {
        batch(() => {
          setBusy(false);
          apply(settings);
        });
      }
    } catch (err) {
      if (mounted) setError((err as Error).message);
    } finally {
      if (mounted) setBusy(false);
    }
  };

  onMount(() => {
    void load();
  });

  const setEndpoint = (value: string) => {
    const next = value.trim();
    if (endpoint() && endpoint() !== modelEndpoint(next)) setForm('api_key', '');
    setForm('ws_url', next);
    setSaveNotice('');
  };

  // Clear stale probe result whenever endpoint / key changes.
  createEffect(
    on(
      () => [endpoint(), form.api_key, clearKey(), saved()],
      () => {
        probeCtrl?.abort();
        probeCtrl = undefined;
        setTesting(false);
        setProbeResult(undefined);
      },
    ),
  );

  const canTest = () =>
    !clearKey() && !!endpoint() && !!(form.api_key || (!changedHost() && saved()?.api_key));

  const runProbe = async () => {
    if (testing() || !canTest()) return;
    const controller = new AbortController();
    probeCtrl = controller;
    const timeout = window.setTimeout(() => controller.abort(), 6000);
    setTesting(true);
    setProbeResult(undefined);
    let code: ProbeResult = 'network';
    try {
      const response = await testQwenConnection(
        controller.signal,
        form.api_key ? { ws_url: endpoint(), api_key: form.api_key } : undefined,
      );
      const value = response.ok && (await response.json())?.result;
      if (
        !controller.signal.aborted &&
        typeof value === 'string' &&
        Object.prototype.hasOwnProperty.call(probeMessages, value)
      ) {
        code = value as ProbeResult;
      }
    } catch {
      // Never leak raw cloud or network error strings.
    } finally {
      window.clearTimeout(timeout);
      if (mounted && probeCtrl === controller && generation === configGeneration()) {
        probeCtrl = undefined;
        setTesting(false);
        setProbeResult(code);
      }
    }
  };

  const refreshRuntime = async () => {
    if (refreshing() || !saved()) return;
    const base = saved();
    setRefreshing(true);
    try {
      const next = await fetchQwenSettings();
      if (!mounted || generation !== configGeneration() || base !== saved()) return;
      setSnapshot(next);
      setRefreshFailed(false);
    } catch {
      if (mounted && base === saved()) setRefreshFailed(true);
    } finally {
      if (mounted) setRefreshing(false);
    }
  };

  const hotSave = () =>
    saved()?.restart_required === false &&
    !!saved()?.running_voice &&
    derivedEnabled() &&
    saved()?.enabled === true &&
    !changedHost() &&
    !form.api_key &&
    !clearKey() &&
    saved()?.model === LOCKED_MODEL;

  const validInputs = () =>
    selectable(form.voice) &&
    (voiceMode() === 'builtin' || (!!form.custom_voice && validCustomVoice(form.custom_voice))) &&
    validCustomVoice(form.custom_voice ?? '') &&
    validDefaultCity(form.default_city ?? '') &&
    !invalidAddress() &&
    !needsKey() &&
    (clearKey() || (!!endpoint() && !!(form.api_key || saved()?.api_key)));

  const canSave = () => !!saved() && !busy() && !profileSaving() && dirty() && validInputs();

  const submitSave = async () => {
    if (!canSave()) return;
    const isHot = hotSave();
    if (
      form.custom_voice &&
      endpoint().toLowerCase() !== modelEndpoint(saved()!.ws_url).toLowerCase() &&
      !window.confirm(
        zh()
          ? '模型主机已更换，请确认复刻音色 ID 属于新业务空间。继续保存吗？'
          : 'The model host changed. Does the voice ID belong to the new workspace? Continue saving?',
      )
    ) {
      return;
    }

    setBusy(true);
    setError('');
    setSaveNotice('');
    try {
      const status = await reloadStatus();
      if (generation !== configGeneration() || !status.qwen_state || status.qwen_https !== true) return;
      const trimmedCity = (form.default_city ?? '').trim();
      setForm('default_city', trimmedCity);
      const nextEnabled = derivedEnabled();
      const result = await saveQwenSettings(
        {
          enabled: nextEnabled,
          api_key: clearKey() ? '' : form.api_key,
          ws_url: endpoint() || inactiveEndpoint(saved()!.ws_url),
          model: LOCKED_MODEL,
          voice: form.voice,
          custom_voice: form.custom_voice ?? '',
          default_city: trimmedCity,
          vad_mode: LOCKED_VAD,
          idle_seconds: LOCKED_IDLE,
        },
        clearKey(),
      );
      if (generation !== configGeneration()) return;
      if (
        result.model !== LOCKED_MODEL ||
        result.voice !== form.voice ||
        result.vad_mode !== LOCKED_VAD ||
        (result.idle_seconds ?? 15) !== LOCKED_IDLE ||
        (result.custom_voice ?? '') !== (form.custom_voice ?? '') ||
        (result.default_city ?? '') !== trimmedCity
      ) {
        throw new Error(t('qwenSaveError'));
      }
      if (nextEnabled && (result.enabled !== true || !result.api_key || result.recovery_required)) {
        throw new Error(t('qwenSaveError'));
      }
      apply(result);
      if (isHot && result.restart_required === false) {
        setSaveNotice(zh() ? '已保存，将在下次唤醒时免重启生效。' : 'Saved. Applies on the next wake.');
        return;
      }
      setConfirmOpen(true);
    } catch (err) {
      if (mounted) setError((err as Error).message || t('qwenSaveError'));
    } finally {
      if (mounted) setBusy(false);
    }
  };

  const describe = (voice?: string, custom?: string, city?: string) => {
    if (!voice || !selectable(voice)) return '—';
    const voiceLabel = custom
      ? `${custom}${zh() ? `（语气 ${voice}）` : ` (style ${voice})`}`
      : voice;
    const cityLabel = city || (zh() ? '自动按 IP 定位' : 'Auto IP location');
    return `${voiceLabel} · ${cityLabel}`;
  };

  const workspaceHost = () => {
    const ep = modelEndpoint(saved()?.ws_url ?? '');
    const m = /^wss:\/\/([^/]+)/.exec(ep);
    return m ? m[1] : '—';
  };

  return (
    <section class="q-console rh-view rh-voice-view">
      <header class="qc-hud rh-hud">
        <div class="rh-hud-left">
          <h1>
            ESP-CLAW S31 <span>//</span> {zh() ? '语音交互控制台 · Sophia' : 'VOICE CONSOLE · Sophia'}
          </h1>
          <Show when={available()}>
            <div class="rh-subtabs" role="tablist" aria-label={zh() ? '语音台子页' : 'Voice sub-views'}>
              <a
                href="#voice"
                class="rh-subtab qc-back-setup"
                classList={{ 'rh-subtab-active': !props.persona }}
                aria-current={!props.persona ? 'page' : undefined}
              >
                {zh() ? '语音与音色' : 'Voice & Tone'}
              </a>
              <a
                href="#persona"
                class="rh-subtab qc-open-persona"
                classList={{ 'rh-subtab-active': props.persona }}
                aria-current={props.persona ? 'page' : undefined}
              >
                {zh() ? '人设与记忆档案' : 'Persona & Memory'}
              </a>
            </div>
          </Show>
        </div>

        <div class="rh-hud-right">
          <span class="rh-defaults-chip">
            {zh() ? '默认锁定：qwen3.8 · semantic_vad · 15s' : 'Locked: qwen3.8 · semantic_vad · 15s'}
          </span>
          <span
            class="qc-protocol rh-protocol-pill"
            classList={{ 'qc-connected': deviceConnected() && available() }}
          >
            {secure ? 'HTTPS' : 'HTTP'} · {deviceConnected() ? t('qwenDeviceOnline') : t('qwenDeviceOffline')}
          </span>
        </div>
      </header>

      <Show
        when={available()}
        fallback={
          <div class="rh-voice-content">
            <section class="qc-panel rh-card-gold">
              <div class="rh-panel-head">
                <h2>
                  <span>01 //</span> {t('qwenQuickLink')}
                </h2>
              </div>
              <Show
                when={!secure && appStatus()?.qwen_https === true}
                fallback={<Banner kind="error" message={t('qwenHttpsDown')} />}
              >
                <p class="qc-note">{t('qwenHttpsOnly')}</p>
                <p class="qc-note">{t('qwenVerify')}</p>
                <a
                  class="qc-apply rh-cta-yellow"
                  href={'https://' + window.location.hostname + '/#voice'}
                  rel="noreferrer"
                >
                  <span>{t('qwenOpenHttps')}</span>
                  <span>HTTPS ▶</span>
                </a>
              </Show>
            </section>
          </div>
        }
      >
        <Show
          when={!props.persona}
          fallback={
            <div class="qc-persona rh-persona-content">
              <Show
                when={saved()}
                fallback={
                  <Show when={!busy()} fallback={<div class="rh-loading-box">{t('statusLoading')}</div>}>
                    <Button class="qc-tool" onClick={() => void load()}>
                      {t('configReload')}
                    </Button>
                  </Show>
                }
              >
                <RhodesProfileCard
                  voice={form.voice}
                  disabled={busy() || profileSaving()}
                  onDirty={setProfileDirty}
                  onSaving={setProfileSaving}
                  onMeta={props.onPersonaMeta}
                />
              </Show>
            </div>
          }
        >
          <div class="rh-voice-content">
            <Show when={saved()?.recovery_required}>
              <Banner kind="error" message={t('qwenRecovery')} />
            </Show>
            <Banner kind="error" message={error()} />
            <Show when={saveNotice()}>
              <div class="rh-save-ok" role="status">
                ● {saveNotice()}
              </div>
            </Show>

            <Show
              when={saved()}
              fallback={
                <Show when={busy()} fallback={<Button onClick={() => void load()}>{t('configReload')}</Button>}>
                  <div class="rh-loading-box">{t('statusLoading')}</div>
                </Show>
              }
            >
              {/* Top Collapsible Cloud Access Bar (Auto-enables with valid Key) */}
              <section
                class="rh-cloud-bar"
                classList={{ 'rh-cloud-ready': hasSavedCreds() && !clearKey(), 'rh-cloud-open': credOpen() }}
              >
                <div class="rh-cloud-summary">
                  <div class="rh-cloud-status">
                    <span class="rh-cloud-dot" />
                    <div>
                      <strong>
                        {hasSavedCreds() && !clearKey()
                          ? zh()
                            ? '百炼云端已接入（有 Key 自动启用）'
                            : 'Model Studio Connected (Auto-enabled)'
                          : zh()
                            ? '尚未配置百炼业务空间或 API Key'
                            : 'Model Studio credentials required'}
                      </strong>
                      <p class="rh-cloud-sub">
                        {hasSavedCreds() && !clearKey()
                          ? `${zh() ? '空间' : 'Host'}：${workspaceHost()} · API Key：${saved()!.api_key}`
                          : zh()
                            ? '填写北京业务空间 ID 与 DashScope API Key 后自动启用语音服务'
                            : 'Enter Beijing workspace ID and DashScope API Key to enable voice'}
                      </p>
                    </div>
                  </div>

                  <div class="rh-cloud-actions qc-probe">
                    <Button
                      class="qc-tool rh-btn-outline-gold"
                      disabled={!canTest() || testing() || busy()}
                      onClick={() => void runProbe()}
                    >
                      {testing() ? (zh() ? '正在测试…' : 'Testing…') : zh() ? '⚡ 一键测试连接' : '⚡ Test connection'}
                    </Button>
                    <Button
                      class="qc-tool"
                      aria-expanded={credOpen()}
                      onClick={() => setCredOpen((v) => !v)}
                    >
                      {credOpen()
                        ? zh()
                          ? '收起凭据 ▴'
                          : 'Hide credentials ▴'
                        : zh()
                          ? '修改接入凭据 ▾'
                          : 'Edit credentials ▾'}
                    </Button>
                  </div>
                </div>

                <Show when={probeResult()}>
                  <div
                    class="rh-probe-banner"
                    classList={{
                      'qc-connected': probeResult() === 'ok',
                      'qc-warning': probeResult() !== 'ok',
                    }}
                    role="status"
                  >
                    {probeMessages[probeResult()!][zh() ? 0 : 1]}
                  </div>
                </Show>

                <Show when={credOpen()}>
                  <fieldset class="rh-cloud-drawer" disabled={busy()}>
                    <TextInput
                      fieldClass="qc-entry"
                      label={t('qwenUrl')}
                      hint={t('qwenUrlHint')}
                      error={
                        invalidAddress()
                          ? t('qwenUrlInvalid')
                          : !endpoint() && !clearKey() && (!!form.api_key || !!saved()?.api_key) && t('qwenUrlRequired')
                      }
                      value={form.ws_url}
                      autocomplete="off"
                      spellcheck={false}
                      autocapitalize="none"
                      onInput={(event) => setEndpoint(event.currentTarget.value)}
                    />
                    <Show when={endpoint() && endpoint() !== form.ws_url}>
                      <p class="qc-note rh-completed-url">
                        {zh() ? '自动补全 WSS' : 'Completed WSS'} · <code>{endpoint()}</code>
                      </p>
                    </Show>
                    <div class="rh-key-row">
                      <TextInput
                        fieldClass="qc-entry"
                        type="password"
                        label="DashScope API Key"
                        autocomplete="new-password"
                        hint={saved()?.api_key && endpoint() && !changedHost() ? t('qwenKeyHint') : t('qwenFirstKey')}
                        error={needsKey() && t('qwenKeyChangedHost')}
                        disabled={clearKey()}
                        placeholder={clearKey() || changedHost() || !endpoint() ? '' : saved()?.api_key}
                        maxLength={255}
                        value={form.api_key}
                        onInput={(event) => {
                          setForm('api_key', event.currentTarget.value.trim());
                          setSaveNotice('');
                        }}
                      />
                      <Show when={saved()?.api_key}>
                        <Button
                          class="qc-tool rh-clear-key-btn"
                          aria-pressed={clearKey()}
                          onClick={() => {
                            setClearKey((prev) => !prev);
                            setForm('api_key', '');
                          }}
                        >
                          {clearKey()
                            ? zh()
                              ? '取消清除密钥'
                              : 'Keep saved key'
                            : zh()
                              ? '清除密钥并停用'
                              : 'Clear key'}
                        </Button>
                      </Show>
                    </div>
                  </fieldset>
                </Show>
              </section>

              {/* Main 2-Column Voice Console Workspace */}
              <div class="rh-voice-grid">
                {/* Left Column: 01 Voice Radar State + 02 Volume DRC + 03 Default Weather City */}
                <div class="rh-voice-left">
                  <section class="qc-status rh-card-gold rh-radar-panel">
                    <div class="rh-panel-head">
                      <h2>
                        <span>01 //</span> {zh() ? '实时语音状态' : 'VOICE STATUS'}
                      </h2>
                      <span
                        class="rh-state-badge"
                        classList={{
                          'rh-state-good': voiceState() === 'sleeping' || voiceState() === 'ready',
                          'rh-state-err': voiceState() === 'error',
                          'rh-state-warn': voiceState() === 'connecting' || voiceState() === 'unconfigured',
                        }}
                      >
                        {stateCodes[voiceState()] ?? 'STANDBY'}
                      </span>
                    </div>

                    <div class="rh-hero-state" role="status">
                      <span
                        class="rh-hero-bar"
                        classList={{
                          'rh-bar-err': voiceState() === 'error',
                          'rh-bar-gold': voiceState() === 'connecting' || voiceState() === 'unconfigured',
                        }}
                      />
                      <div class="rh-hero-copy">
                        <b class="rh-hero-title" classList={{ 'qc-warning': voiceState() === 'error' }}>
                          {t(stateLabels[voiceState()] ?? 'qwenStandby')}
                        </b>
                        <span class="rh-hero-sub">
                          {zh()
                            ? 'WakeNet 10「Sophia」 · 打断词：等一下 / 暂停 / 停一下'
                            : 'WakeNet 10 “Sophia” · Stop: 等一下 / 暂停 / 停一下'}
                        </span>
                      </div>
                    </div>

                    <VoiceRadarCanvas state={voiceState()} />

                    <div class="rh-voice-cap-strip">
                      {snapshot()?.running_custom_voice || saved()?.running_custom_voice
                        ? zh()
                          ? `当前发声：自定义复刻音色 · ${shortVoiceTag(snapshot()?.running_custom_voice || saved()?.running_custom_voice)}`
                          : `Speaking: Cloned · ${shortVoiceTag(snapshot()?.running_custom_voice || saved()?.running_custom_voice)}`
                        : zh()
                          ? `当前发声：内置音色 ${snapshot()?.running_voice || saved()?.voice || 'Momo'} · 问候预取就绪`
                          : `Speaking: Built-in ${snapshot()?.running_voice || saved()?.voice || 'Momo'}`}
                    </div>
                    <Show when={voiceState() !== 'sleeping' && appStatus()?.qwen_reason}>
                      <p class="qc-note" classList={{ 'qc-warning': voiceState() === 'error' }}>
                        {appStatus()?.qwen_reason}
                      </p>
                    </Show>
                  </section>

                  <Show when={deviceConnected()}>
                    <QwenVolume />
                  </Show>

                  {/* 03 // Default Weather City (Optional single-line input) */}
                  <section class="qc-panel rh-card-cyan rh-weather-panel">
                    <div class="rh-panel-head">
                      <h2>
                        <span>03 //</span> {zh() ? '默认天气城市（选填）' : 'Default Weather City'}
                      </h2>
                      <span class="rh-badge-cyan">Open-Meteo</span>
                    </div>
                    <TextArea
                      label={zh() ? '默认天气城市（留空自动按 IP 定位）' : 'Default weather city (blank for IP location)'}
                      rows={1}
                      style={{ 'min-height': 'auto' }}
                      autocomplete="off"
                      placeholder={zh() ? '留空 · 自动按公网 IP 定位' : 'Blank · Auto IP geolocation'}
                      value={form.default_city ?? ''}
                      onInput={(event) => {
                        setForm('default_city', event.currentTarget.value);
                        setSaveNotice('');
                      }}
                      hint={
                        zh()
                          ? '直接问“今天天气怎么样”使用此城市；语音可随时指定任意城市。保存后下次唤醒生效。'
                          : 'Used when no city is spoken. Applies on next wake.'
                      }
                      error={
                        !validDefaultCity(form.default_city ?? '') &&
                        (zh()
                          ? '城市名最多 63 个 UTF-8 字节，不能包含控制字符或网址。'
                          : 'Max 63 UTF-8 bytes without control characters or URLs.')
                      }
                    />
                  </section>
                </div>

                {/* Right Column: 04 Voice Mode Switch + Custom Cloned Voice Card + 3 Operator Cards + Live vs Pending + Single Primary Save CTA */}
                <fieldset class="qc-panel rh-card-gold rh-voice-right" disabled={busy() || profileSaving()}>
                  <div class="rh-panel-head">
                    <div>
                      <span class="rh-mono-eyebrow">04 // {zh() ? '发声模式与音色切换' : 'VOICE MODE & TIMBRE'}</span>
                      <h2>{zh() ? '切换内置音色 / 自定义复刻音色' : 'Built-in vs Custom Cloned Voice'}</h2>
                    </div>
                    <span class="rh-sec-note">{zh() ? '保存后下次唤醒免重启生效' : 'Hot-reloads on next wake'}</span>
                  </div>

                  {/* Explicit 2-Mode Switch */}
                  <div class="rh-voice-mode-bar" role="tablist" aria-label={zh() ? '发声模式切换' : 'Voice mode'}>
                    <button
                      type="button"
                      role="tab"
                      class="rh-voice-mode-btn"
                      classList={{ 'rh-voice-mode-active': voiceMode() === 'builtin' }}
                      aria-selected={voiceMode() === 'builtin'}
                      onClick={() => switchVoiceMode('builtin')}
                    >
                      <span class="rh-vm-code">MODE 01</span>
                      <strong>{zh() ? '内置干员音色' : 'Built-in Operator'}</strong>
                      <small>{zh() ? '使用 Momo / Cici / Tina 原声发声' : 'Momo / Cici / Tina native voice'}</small>
                    </button>
                    <button
                      type="button"
                      role="tab"
                      class="rh-voice-mode-btn rh-voice-mode-custom"
                      classList={{ 'rh-voice-mode-active': voiceMode() === 'custom' }}
                      aria-selected={voiceMode() === 'custom'}
                      onClick={() => switchVoiceMode('custom')}
                    >
                      <span class="rh-vm-code">MODE 02</span>
                      <strong>{zh() ? '自定义复刻音色' : 'Custom Cloned Voice'}</strong>
                      <small>
                        {form.custom_voice || lastCustomId()
                          ? zh()
                            ? `已就绪：${shortVoiceTag(form.custom_voice || lastCustomId())}`
                            : `Ready: ${shortVoiceTag(form.custom_voice || lastCustomId())}`
                          : zh()
                            ? '使用百炼 voice_id 接管实际发声'
                            : 'Use Model Studio voice_id'}
                      </small>
                    </button>
                  </div>

                  {/* Dedicated 04 Custom Cloned Voice Panel (Shown prominently when Custom Mode is active) */}
                  <Show when={voiceMode() === 'custom'}>
                    <div class="rh-custom-hero-card">
                      <div class="rh-custom-hero-top">
                        <div>
                          <span class="rh-mono-eyebrow">04 // {zh() ? '百炼自定义复刻发声（覆盖内置原声）' : 'CLONED VOICE OUTPUT'}</span>
                          <strong class="rh-custom-hero-name">
                            {form.custom_voice
                              ? shortVoiceTag(form.custom_voice)
                              : zh()
                                ? '请粘贴百炼复刻 voice_id'
                                : 'Paste Model Studio voice_id'}
                          </strong>
                        </div>
                        <span
                          class="rh-op-badge rh-custom-badge"
                          classList={{ 'rh-custom-badge-live': !!saved()?.custom_voice && form.custom_voice === saved()?.custom_voice }}
                        >
                          {saved()?.custom_voice && form.custom_voice === saved()?.custom_voice
                            ? zh()
                              ? '✓ 当前发声 · 复刻'
                              : '✓ Active · Cloned'
                            : zh()
                              ? '待保存 · 复刻'
                              : 'Draft · Cloned'}
                        </span>
                      </div>

                      <div class="rh-custom-voice-row">
                        <TextArea
                          label={zh() ? '百炼复刻音色 ID（北京 qwen3.8-omni-flash-realtime）' : 'Model Studio voice ID'}
                          rows={2}
                          style={{ 'min-height': 'auto' }}
                          autocomplete="off"
                          autocapitalize="none"
                          placeholder={zh() ? '例如：qwen-omni-vc-hajimi-voice-...' : 'e.g. qwen-omni-vc-hajimi-voice-...'}
                          value={form.custom_voice ?? ''}
                          onInput={(event) => {
                            const val = event.currentTarget.value.trim();
                            setForm('custom_voice', val);
                            if (val) setLastCustomId(val);
                            setSaveNotice('');
                          }}
                          hint={
                            zh()
                              ? '复刻音色接管实际发声（打断提示自动切为 80 ms 短提示音）；切回内置音色只需点上方「MODE 01 内置干员音色」再保存，本 ID 会自动记住。'
                              : 'Cloned voice handles speech output (80 ms stop cue). Click MODE 01 above to switch back without losing this ID.'
                          }
                          error={
                            !form.custom_voice
                              ? zh()
                                ? '自定义复刻模式下请填写 8–256 位 voice_id，或点上方切回「内置干员音色」。'
                                : 'Enter a voice_id or switch back to Built-in mode above.'
                              : !validCustomVoice(form.custom_voice ?? '') &&
                                (zh()
                                  ? '请输入 8–256 个英文字母、数字、短横线或下划线，以字母开头，以字母或数字结尾。'
                                  : 'Use 8–256 ASCII letters, digits, hyphens or underscores.')
                          }
                        />
                        <Button
                          class="qc-tool rh-clear-voice-btn"
                          size="xs"
                          disabled={!form.custom_voice}
                          onClick={() => {
                            setForm('custom_voice', '');
                            setSaveNotice('');
                          }}
                        >
                          {zh() ? '清空 ID' : 'Clear ID'}
                        </Button>
                      </div>
                    </div>
                  </Show>

                  <div class="rh-archetype-head">
                    <span class="rh-mono-eyebrow">
                      {voiceMode() === 'custom'
                        ? zh()
                          ? '05 // 性格与语气基底（仅决定说话风格，实际声音由上方复刻音色发声）'
                          : '05 // STYLE ARCHETYPE (TONE ONLY · CLONED VOICE SPEAKS)'
                        : zh()
                          ? '05 // 选择内置干员发声音色与语气风格'
                          : '05 // SELECT BUILT-IN OPERATOR VOICE'}
                    </span>
                  </div>

                  <RhodesVoiceCards
                    voice={form.voice}
                    savedVoice={saved()!.voice}
                    customActive={voiceMode() === 'custom'}
                    disabled={busy() || profileSaving()}
                    onSelect={(voice) => {
                      setForm('voice', voice);
                      setSaveNotice('');
                    }}
                  />

                  {/* Running vs Next-Wake Snapshot */}
                  <div class="qc-note qc-runtime rh-runtime-box" aria-live="polite">
                    <div class="qc-row rh-runtime-head">
                      <strong>{zh() ? '本次运行' : 'Running now'}</strong>
                      <Button size="xs" class="qc-tool" disabled={refreshing()} onClick={() => void refreshRuntime()}>
                        {zh() ? '刷新运行值' : 'Refresh runtime'}
                      </Button>
                    </div>
                    <p class="rh-runtime-live">
                      {snapshot()?.running_voice === ''
                        ? zh()
                          ? '语音服务未运行'
                          : 'Voice service is inactive'
                        : describe(
                            snapshot()?.running_voice ?? saved()?.voice,
                            snapshot()?.running_custom_voice ?? saved()?.custom_voice,
                            snapshot()?.running_default_city ?? saved()?.default_city,
                          )}
                    </p>
                    <Show when={snapshot()?.wake_pending && snapshot()?.running_voice}>
                      <p class="rh-runtime-pending">
                        {zh() ? '已保存 · 下次唤醒' : 'Saved · Next wake'} ·{' '}
                        {describe(snapshot()?.voice, snapshot()?.custom_voice, snapshot()?.default_city)}
                      </p>
                    </Show>
                    <Show when={snapshot()?.persona_pending && snapshot()?.running_voice}>
                      <p class="rh-runtime-pending">
                        {zh() ? '已保存人设，下次唤醒生效。' : 'Saved persona applies on next wake.'}
                      </p>
                    </Show>
                    <Show when={snapshot()?.restart_required}>
                      <p class="qc-warning">{zh() ? '凭据或地址已更改，待重启生效。' : 'Restart required for saved credentials.'}</p>
                    </Show>
                    <Show when={refreshFailed()}>
                      <p class="qc-warning">{zh() ? '未能刷新，请重试。' : 'Refresh failed.'}</p>
                    </Show>
                  </div>

                  {/* SINGLE Primary Yellow Chamfered Save Button */}
                  <Button
                    class="qc-apply rh-cta-yellow rh-single-save"
                    disabled={!canSave()}
                    onClick={() => void submitSave()}
                  >
                    <span>
                      {hotSave()
                        ? zh()
                          ? '保存语音配置（免重启 · 下次唤醒生效）'
                          : 'Save voice config (next wake)'
                        : clearKey()
                          ? zh()
                            ? '清除密钥并重启停用语音'
                            : 'Clear key & restart'
                          : zh()
                            ? '保存语音配置并重启生效'
                            : 'Save voice config & restart'}
                    </span>
                    <span>{hotSave() ? 'SAVE · NEXT WAKE ▶' : 'SAVE & RESTART ▶'}</span>
                  </Button>

                  <p class="qc-note">{t('qwenDescription')}</p>

                  {/* Bottom Hazard Quick Entry to Persona & Memory Archive */}
                  <div class="rh-persona-banner">
                    <div class="rh-hazard-bar" aria-hidden="true" />
                    <div class="rh-persona-banner-inner">
                      <div>
                        <strong>{zh() ? '想定制共同性格底色、人物关系或 10 条长期记忆？' : 'Customize shared soul, relations & 10 memories?'}</strong>
                        <p class="qc-note">
                          {zh()
                            ? '本地 DATA 事务存储 · 4 位成员档案独立隔离，通话中仍可热保存底色与语气'
                            : 'Local DATA transactional archive · 4 isolated member slots'}
                        </p>
                      </div>
                      <a class="qc-tool rh-btn-outline-gold rh-open-archive-link" href="#persona">
                        {zh() ? '打开人设与记忆档案 ›' : 'Open Persona Archive ›'}
                      </a>
                    </div>
                  </div>
                </fieldset>
              </div>
            </Show>
          </div>
        </Show>
      </Show>

      <RestartConfirmModal
        open={confirmOpen()}
        subtitle={t('qwenRestart')}
        onClose={() => setConfirmOpen(false)}
        onConfirm={() => {
          setConfirmOpen(false);
          props.onRestartRequest(false);
        }}
      />
    </section>
  );
};
