import { batch, createEffect, createMemo, createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import {
  fetchQwenSettings,
  saveQwenSettings,
  saveQwenWifi,
  type QwenDiagnostics,
  type QwenResponse,
  type QwenSettings,
} from '../api/client';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { SavePanel } from '../components/ui/SavePanel';
import { Switch } from '../components/ui/Switch';
import { t } from '../i18n';
import { appStatus, configGeneration, deviceConnected, reloadStatus } from '../state/config';
import { useDirtyTracker } from '../state/dirty';
import { QwenConversation, validDiagnostics } from './QwenConversation';
import { createWifiConfig, QwenWifi } from './QwenWifi';
import './QwenPage.css';
import { QwenRecording } from './QwenRecording';
import { QwenPersonaPage } from './QwenPersonaPage';

const stateLabels = {
  disabled: 'qwenDisabled',
  unconfigured: 'qwenMissing',
  connecting: 'qwenConnecting',
  ready: 'qwenReady',
  error: 'qwenError',
  standby: 'qwenStandby',
  sleeping: 'qwenSleeping',
} as const;

const audioModel = 'qwen-audio-3.1-realtime-flash';
const audioVoice = 'xuxiaoqiao_v3.1';
const omniDefaults = {
  model: 'qwen3.8-omni-flash-realtime', voice: 'Momo', vad_mode: 'semantic_vad',
} as const;
const modelChoices = [omniDefaults.model, 'qwen3.5-omni-flash-realtime', 'qwen3.5-omni-plus-realtime'];
const validId = (value: string, limit: number) =>
  value.length <= limit && /^[a-zA-Z0-9][a-zA-Z0-9._-]*$/.test(value);
const runtimeModel = () => {
  const model = appStatus()?.qwen_model;
  return typeof model === 'string' && (!model || validId(model, 95)) ? model : undefined;
};

// Mirror the firmware's public DNS and signed HTTPS path rules. The browser
// must never fetch, preview or resolve the user's enrollment URL.
function validReference(url: string) {
  if (url.length > 1023) return false;
  const match = /^https:\/\/([a-zA-Z0-9.-]+)(?::443)?\/([^?].*)$/.exec(url);
  if (!match?.[1] || !match[2] || match[1].length > 253) return false;
  const labels = match[1].split('.');
  const tld = labels.at(-1)!.toLowerCase();
  return labels.length >= 2 && /^[a-z]{2,63}$/.test(tld) &&
    !['localhost', 'local', 'lan', 'internal', 'home', 'arpa', 'invalid', 'test', 'onion'].includes(tld) &&
    labels.every((label) => /^[a-zA-Z0-9-]{1,63}$/.test(label) && !label.startsWith('-') && !label.endsWith('-')) &&
    /^[a-zA-Z0-9._~:/?@!$&()*+,;=%-]+$/.test(match[2]) &&
    !/%(?![a-fA-F0-9]{2})|%[01]|%7[fF]/.test(match[2]);
}

type QwenProps = {
  onRestartRequest: (wifiChange?: boolean) => void;
  onPersonaChange?: (open: boolean) => void;
};

export const QwenPage: Component<QwenProps> = (props) => {
  const state = () => appStatus()?.qwen_state ?? 'standby';
  const secure = window.location.protocol === 'https:';
  const available = () => secure && appStatus()?.qwen_state && appStatus()?.qwen_https === true;
  const [requested, setRequested] = createSignal(window.location.hash === '#persona');
  const persona = () => !!available() && requested();
  const title = () => persona() ? t('qwenPersonaTitle') : t('qwenConsole');
  createEffect(() => {
    document.title = title();
    props.onPersonaChange?.(persona());
  });
  onCleanup(() => {
    document.title = t('docTitle');
    props.onPersonaChange?.(false);
  });
  const ip = (value: string | undefined) => value && value !== '0.0.0.0' ? value : '—';
  return (
    <section class="q-console">
      <header class="qc-hud">
        <h1>S31 <span>//</span> {title()}</h1>
        <Show when={available()}>
          <a class={persona() ? 'qc-nav qc-back-setup' : 'qc-nav qc-open-persona'}
            href={persona() ? '#qwen' : '#persona'}>
            {persona() ? t('qwenPersonaBack') : t('qwenPersonaOpen')}
          </a>
        </Show>
        <span class="qc-protocol" classList={{ 'qc-connected': deviceConnected() && !!available() }}>
          {secure ? 'HTTPS' : 'HTTP'} · {deviceConnected() ? t('qwenDeviceOnline') : t('qwenDeviceOffline')}
        </span>
      </header>
      <div class={persona() ? 'qc-persona' : 'qc-grid'}>
        <Show when={!persona()}>
        <div class="qc-side">
          <section class="qc-status">
            <h2><span>01 //</span> {t('qwenNetworkStatus')}</h2>
            <strong>{t(appStatus()?.wifi_connected ? 'statusOnline' : 'statusOffline')}</strong>
            <Show when={appStatus()?.wifi_mode}>
              <div class="qc-metric">
                <span>{t('sysInfoMode')}</span><code>{appStatus()?.wifi_mode?.toUpperCase()}</code>
              </div>
            </Show>
            <div class="qc-metric">
              <span>{t('qwenRouterAddress')}</span><code>{ip(appStatus()?.ip)}</code>
            </div>
            <div class="qc-metric">
              <span>{t('qwenHotspotAddress')}</span>
              <code>{appStatus()?.ap_active ? ip(appStatus()?.ap_ip) : t('qwenInactive')}</code>
            </div>
            <Show when={appStatus()?.ap_active && appStatus()?.ap_ssid}>
              <div class="qc-metric"><span>{t('qwenApName')}</span><code>{appStatus()?.ap_ssid}</code></div>
            </Show>
            <div class="qc-metric" role="status">
              <span>{t('qwenRuntime')}</span>
              <b classList={{ 'qc-warning': state() === 'error' }}>{t(stateLabels[state()] ?? 'qwenStandby')}</b>
            </div>
            <Show when={available()}>
              <div class="qc-model">
                <span>{t('qwenCurrentModel')}</span>
                <code>{runtimeModel() === undefined ? t('qwenUnknownModel') : runtimeModel() || t('qwenNoModel')}</code>
              </div>
            </Show>
            <Show when={state() !== 'sleeping' && appStatus()?.qwen_reason}>
              <p class="qc-note" classList={{ 'qc-warning': state() === 'error' }}>
                {appStatus()?.qwen_reason?.startsWith('Voiceprint verification unavailable')
                  ? t('qwenVoiceprintUnavailable') : appStatus()?.qwen_reason}
              </p>
            </Show>
          </section>
          <div class="qc-guide">
            <p>{t('qwenWakeGuide')}</p>
            <p class="qc-warning">{t('qwenDescription')}</p>
            <Show when={appStatus()?.qwen_https === true}>
              <p class="qc-note">{t('qwenVerify')}</p>
            </Show>
          </div>
        </div>
        </Show>
        <Show when={available()} fallback={
          <div class="qc-panel">
            <h2><span>02 //</span> {t('qwenQuickLink')}</h2>
            <Show when={!secure && appStatus()?.qwen_https === true}
              fallback={<Banner kind="error" message={t('qwenHttpsDown')} />}>
              <p>{t('qwenHttpsOnly')}</p>
              <a class="qc-apply" href={'https://' + window.location.hostname + '/#qwen'} rel="noreferrer">
                <span>{t('qwenOpenHttps')}</span><span>HTTPS ›</span>
              </a>
            </Show>
          </div>
        }>
          <QwenForm onRestartRequest={props.onRestartRequest} persona={persona()} onNavigate={setRequested} />
        </Show>
      </div>
    </section>
  );
};

const QwenForm: Component<QwenProps & { persona: boolean; onNavigate: (open: boolean) => void }> = (props) => {
  const generation = configGeneration();
  const [saved, setSaved] = createSignal<QwenResponse>();
  const [initialDiagnostics, setInitialDiagnostics] = createSignal<QwenDiagnostics>();
  const [form, setForm] = createStore<QwenSettings>({
    enabled: false,
    api_key: '',
    ws_url: '',
    model: '',
    voice: '',
    vad_mode: 'semantic_vad',
  });
  const wifi = createWifiConfig();
  const { edited: wifiEdited, visible: showWifi } = wifi;
  const [clearKey, setClearKey] = createSignal(false);
  const [personal, setPersonal] = createSignal(false);
  const [advancedOpen, setAdvancedOpen] = createSignal(false);
  const [reference, setReference] = createSignal('');
  const [clearReference, setClearReference] = createSignal(false);
  let normal: Pick<QwenSettings, 'model' | 'voice' | 'vad_mode'> = omniDefaults;
  let personalVoice = audioVoice;
  const legacy = () => typeof saved()?.has_voiceprint !== 'boolean';
  // Keep an existing model parameter in sync without rewriting an edited host or path.
  const withModel = (model: string) => ({
    model,
    ws_url: validId(model, 95)
      ? form.ws_url.replace(/\?model=[a-zA-Z0-9][a-zA-Z0-9._-]{0,94}$/, '?model=' + model)
      : form.ws_url,
  });
  const switchMode = (value: boolean) => batch(() => {
    if (value) {
      normal = { model: form.model, voice: form.voice, vad_mode: form.vad_mode };
      setForm({ ...withModel(audioModel), voice: personalVoice, vad_mode: 'smart_turn_v2' });
    } else {
      personalVoice = form.voice;
      setForm({ ...normal, ...withModel(normal.model) });
    }
    setPersonal(value);
    setClearReference(false);
  });
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal('');
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const dirty = createMemo(() => {
    const base = saved();
    if (!base) return false;
    return (
      clearKey() ||
      personal() !== !!base.has_voiceprint ||
      !!reference() ||
      !!form.api_key ||
      form.enabled !== base.enabled ||
      form.ws_url !== base.ws_url ||
      form.model !== base.model ||
      form.voice !== base.voice ||
      form.vad_mode !== base.vad_mode
    );
  });
  const [profileDirty, setProfileDirty] = createSignal(false);
  const [profileSaving, setProfileSaving] = createSignal(false);
  const [preview, setPreview] = createSignal<string>();
  const cardChanged = () => preview() !== undefined && preview() !== form.voice;
  useDirtyTracker('qwen', () => dirty() || wifiEdited() || profileDirty() || cardChanged());

  const workspace = () =>
    form.ws_url.match(
      /^wss:\/\/([a-zA-Z0-9-]+)\.(cn-beijing|ap-southeast-1)\.maas\.aliyuncs\.com\/api-ws\/v1\/realtime(?:\?model=[a-zA-Z0-9][a-zA-Z0-9._-]{0,94})?$/,
    );
  const setWorkspace = (value: string) => {
    const id = value.trim();
    const region = workspace()?.[2] ??
      (form.ws_url.startsWith('wss://dashscope-intl.aliyuncs.com/') ? 'ap-southeast-1' : 'cn-beijing');
    const host = id
      ? id + '.' + region + '.maas.aliyuncs.com'
      : region === 'cn-beijing' ? 'dashscope.aliyuncs.com' : 'dashscope-intl.aliyuncs.com';
    const query = validId(form.model, 95) ? '?model=' + form.model : '';
    setForm('ws_url', 'wss://' + host + '/api-ws/v1/realtime' + query);
  };
  const needsKey = () =>
    !!saved()?.api_key &&
    !clearKey() &&
    !form.api_key &&
    form.ws_url.split('?')[0] !== saved()?.ws_url.split('?')[0];

  const missingWorkspace = () => form.model.startsWith('qwen3.8-') &&
    !/^[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?$/.test(workspace()?.[1] ?? '');
  const changingHost = () => form.ws_url.split('?')[0] !== saved()?.ws_url.split('?')[0];
  const deletingReference = () => !!saved()?.has_voiceprint && !personal();
  const referenceError = () => {
    if (!personal()) return deletingReference() && !clearReference() && t('qwenConfirmClear');
    if (reference()) return !validReference(reference()) && t('qwenInvalidReference');
    if (!saved()?.has_voiceprint) return t('qwenReferenceRequired');
    return changingHost() && t('qwenReferenceHost');
  };
  const validModel = () => validId(form.model, 95) && (form.model === audioModel) === personal();
  const ordinaryVoice = (voice: string, model: string) =>
    voice === 'Momo' || voice === 'Tina' || (voice === 'Cici' && model.startsWith('qwen3.8-'));
  const selectable = (voice: string) => personal()
    ? [audioVoice, 'longwan_v3.1', 'longanlingxi_v3.1'].includes(voice)
    : ordinaryVoice(voice, form.model);
  const originalVoice = () => {
    const base = saved();
    return base && base.voice !== 'Cici' && base.model === form.model && !!base.has_voiceprint === personal() &&
      validId(base.voice, 127) && !selectable(base.voice) ? base.voice : undefined;
  };
  const validVoice = () => selectable(form.voice) || form.voice === originalVoice();
  const otherModels = createMemo(() => {
    const choices = new Set([saved()?.model, form.model]);
    return [...choices].filter((id): id is string =>
      !!id && id !== audioModel && !modelChoices.includes(id));
  });
  const changeModel = (model: string) => {
    const keep = ordinaryVoice(form.voice, model) ||
      (model === saved()?.model && form.voice === saved()?.voice);
    setForm({ ...withModel(model), voice: keep ? form.voice : omniDefaults.voice });
  };
  const validMode = () => !referenceError() && validModel() && validVoice() &&
    (personal() ? form.vad_mode === 'smart_turn_v2'
      : form.vad_mode === 'semantic_vad' || form.vad_mode === 'server_vad');

  const apply = (settings: QwenResponse, keepWifi = false) =>
    batch(() => {
      setSaved(settings);
      if (!keepWifi) wifi.reset();
      // The read mask is a placeholder only. Never post it as a replacement.
      const { enabled, ws_url, model, voice, vad_mode } = settings;
      setForm({ enabled, ws_url, model, voice, vad_mode, api_key: '' });
      normal = omniDefaults;
      personalVoice = settings.has_voiceprint ? voice : audioVoice;
      setPersonal(!!settings.has_voiceprint);
      setReference('');
      setClearReference(false);
      setClearKey(false);
      setError('');
    });

  const load = async () => {
    setBusy(true);
    setError('');
    try {
      const settings = await fetchQwenSettings();
      if (generation === configGeneration()) {
        if (validDiagnostics(settings.diagnostics)) setInitialDiagnostics(settings.diagnostics);
        apply(settings);
      }
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  };
  // Preserve the setup draft in memory across both routes. Only an explicit
  // transfer may change its voice. A route change never posts settings.
  const navigate = (next: boolean, transfer = false) => {
    if (props.persona === next) return true;
    if ((busy() && saved()) || wifi.scanning() || profileSaving() || confirmOpen()) return false;
    const voice = preview();
    if (transfer && (!voice || personal() || !selectable(voice) || !cardChanged())) return false;
    if (!next && (profileDirty() || (!transfer && cardChanged())) &&
        !window.confirm(t(transfer ? 'qwenProfileDiscard' : 'qwenPersonaDiscard'))) return false;
    batch(() => {
      if (transfer && voice) setForm('voice', voice);
      setPreview(undefined);
      props.onNavigate(next);
    });
    return true;
  };
  const onHashChange = () => {
    const next = window.location.hash === '#persona';
    if (!navigate(next) || (!next && window.location.hash !== '#qwen')) {
      window.history.replaceState(window.history.state, '', props.persona ? '#persona' : '#qwen');
    }
  };
  onMount(() => {
    onHashChange();
    window.addEventListener('hashchange', onHashChange);
    void load();
  });
  onCleanup(() => window.removeEventListener('hashchange', onHashChange));

  const canStart = () =>
    validMode() && !clearKey() && !needsKey() && !missingWorkspace() &&
    !!(form.api_key || saved()?.api_key) && (!showWifi() || (wifi.router() && !!wifi.payload()));
  const canSave = () =>
    dirty() && !wifiEdited() && validMode() && !needsKey() && !(form.enabled && missingWorkspace());

  const save = async (mode: 'start' | 'wifi' | 'advanced') => {
    if (busy() || profileSaving() || wifi.scanning() || !saved()) return;
    if (mode === 'start' && !canStart()) return;
    if (mode === 'wifi' && (!wifi.payload() || dirty())) return;
    if (mode === 'advanced' && !canSave()) return;
    setBusy(true);
    setError('');
    let wifiSaved = false;
    try {
      const status = await reloadStatus();
      if (generation !== configGeneration() || !status.qwen_state || status.qwen_https !== true)
        return;
      if (mode === 'start' && !canStart()) return;
      if (mode === 'advanced' && !canSave()) return;
      if (mode === 'wifi' && (!wifi.payload() || dirty())) return;
      if (mode !== 'advanced' && showWifi()) {
        const payload = wifi.payload();
        if (!payload) return;
        const reply = await saveQwenWifi(payload);
        if (reply.ok !== true) throw new Error(t('qwenWifiError'));
        wifiSaved = true;
        if (generation !== configGeneration()) return;
        if (mode === 'wifi') {
          wifi.reset();
          props.onRestartRequest(true);
          return;
        }
        // Do not send a key if the device has restarted during provisioning.
        const current = await reloadStatus();
        if (generation !== configGeneration() || !current.qwen_state || current.qwen_https !== true)
          return;
      }
      const result = await saveQwenSettings(
        mode === 'start' ? { ...form, enabled: true } : form,
        clearKey(),
        personal() ? reference() : '',
        deletingReference() && clearReference(),
      );
      if (generation !== configGeneration()) return;
      if (!!result.has_voiceprint !== personal() || result.model !== form.model ||
          result.voice !== form.voice || result.vad_mode !== form.vad_mode)
        throw new Error(t('qwenSaveError'));
      if (mode === 'start' && (result.enabled !== true || !result.api_key || result.recovery_required))
        throw new Error(t('qwenSaveError'));
      apply(result);
      if (mode === 'advanced') setConfirmOpen(true);
      else props.onRestartRequest(wifiSaved);
    } catch (err) {
      if (wifiSaved) setError(t('qwenPartial'));
      else if (mode !== 'advanced' && showWifi()) setError(t('qwenWifiError'));
      else setError(mode === 'start' ? t('qwenSaveError') : (err as Error).message);
    } finally {
      setBusy(false);
    }
  };

  const VoiceSelect: Component = () => (
    <SelectInput
      label={t('qwenVoice')}
      value={form.voice}
      error={!validVoice() && t('qwenInvalidVoice')}
      onChange={(event) => setForm('voice', event.currentTarget.value)}
    >
      <Show when={originalVoice()}>
        {(voice) => <option value={voice()}>{t('qwenOriginalVoice')} · {voice()}</option>}
      </Show>
      <Show when={personal()} fallback={
        <>
          <option value="Momo">{t('qwenMomo')}</option>
          <Show when={form.model.startsWith('qwen3.8-')}><option value="Cici">{t('qwenCici')}</option></Show>
          <option value="Tina">{t('qwenTina')}</option>
        </>
      }>
        <option value={audioVoice}>{t('qwenXiaoqiao')}</option>
        <option value="longwan_v3.1">longwan_v3.1</option>
        <option value="longanlingxi_v3.1">longanlingxi_v3.1</option>
      </Show>
    </SelectInput>
  );

  const NetworkAndVoice: Component = () => (
    <div class="qc-config">
      <Show when={saved()?.recovery_required}>
        <Banner kind="error" message={t('qwenRecovery')} />
      </Show>
      <Banner kind="error" message={error()} />
      <Show when={!saved()}>
        <Show when={busy()} fallback={<Button onClick={() => void load()}>{t('configReload')}</Button>}>
          {t('statusLoading')}
        </Show>
      </Show>
      <Show when={saved()}>
        <fieldset disabled={busy() || wifi.scanning() || profileSaving()} class="qc-config">
          <QwenWifi wifi={wifi} busy={busy()} voiceEdited={dirty()}
            onSave={() => void save('wifi')} onDiscardVoice={() => apply(saved()!, true)} />
          <section class="qc-panel qc-voice">
            <h2><span>03 //</span> {t('qwenVoiceTitle')}</h2>
            <div class="qc-note">
              <Show when={saved()?.model !== runtimeModel()}>
                <p class="flex flex-wrap items-baseline">
                  <span class="font-semibold mr-2">
                    {saved()?.enabled && saved()?.api_key && runtimeModel() !== undefined
                      ? t('qwenPendingModel') : t('qwenConfiguredModel')}
                  </span>
                  <code class="break-all">{saved()?.model}</code>
                </p>
              </Show>
              <Show when={form.model !== saved()?.model}>
                <p class="flex flex-wrap items-baseline">
                  <span class="font-semibold mr-2">{t('qwenDraftModel')}</span>
                  <code class="break-all">{form.model || '—'}</code>
                </p>
              </Show>
            </div>
            <Show when={!personal()}>
              <SelectInput label={t('qwenQuickModel')} value={form.model}
                onChange={(event) => changeModel(event.currentTarget.value)}>
                <For each={modelChoices}>{(id) => <option value={id}>{id}</option>}</For>
                <For each={otherModels()}>{(id) => <option value={id}>{id}</option>}</For>
              </SelectInput>
            </Show>
            <Show when={!personal() && form.model.startsWith('qwen3.5-')}>
              <Button class="qc-tool" onClick={() => changeModel(omniDefaults.model)}>
                {t('qwenUseDefault')}
              </Button>
            </Show>
            <TextInput
              fieldClass="qc-entry"
              label={t('qwenWorkspace')}
              hint={missingWorkspace() && !form.enabled && !form.api_key
                ? t('qwenWorkspaceSetup') : t('qwenWorkspaceHint')}
              error={missingWorkspace() && (form.enabled || !!form.api_key) && t('qwenWorkspaceRequired')}
              value={workspace()?.[1] ?? ''}
              maxLength={63}
              spellcheck={false}
              autocapitalize="none"
              onInput={(event) => setWorkspace(event.currentTarget.value)}
            />
            <TextInput
              fieldClass="qc-entry"
              type="password"
              label="DashScope API Key"
              autocomplete="new-password"
              hint={saved()?.api_key ? t('qwenKeyHint') : t('qwenFirstKey')}
              error={needsKey() && t('qwenKeyChangedHost')}
              disabled={clearKey()}
              placeholder={clearKey() ? '' : saved()?.api_key}
              maxLength={255}
              value={form.api_key}
              onInput={(event) => setForm('api_key', event.currentTarget.value.trim())}
            />
            <Show when={!personal()} fallback={<p class="qc-note">{t('qwenSpeakerMode')} · {form.voice}</p>}>
              <VoiceSelect />
            </Show>
            <Show when={legacy()}>
              <Banner message={t('qwenLegacy')} />
            </Show>
            <Show when={form.voice === 'Serena' || form.voice === audioVoice}>
              <p class="qc-note">{t('qwenTuning')}</p>
            </Show>
            <p class="qc-note">{t('qwenInterrupt')}</p>
            <Show when={showWifi() && wifi.router()}>
              <p class="qc-note">{t('qwenCombinedSave')}</p>
            </Show>
            <Button class="qc-apply" disabled={busy() || wifi.scanning() || !canStart()}
              onClick={() => void save('start')}>
              <span>{t('qwenQuickStart')}</span><span>START ›</span>
            </Button>
            <details open={advancedOpen()} onToggle={(event) => setAdvancedOpen(event.currentTarget.open)}>
              <summary class="qc-summary">{t('qwenAdvanced')}</summary>
              <div class="qc-advanced">
                <Switch
                  class="sm:col-span-2"
                  checked={form.enabled}
                  label={t('qwenEnable')}
                  onChange={(value) => setForm('enabled', value)}
                />
                <TextInput
                  full
                  label={t('qwenUrl')}
                  hint={t('qwenUrlHint')}
                  value={form.ws_url}
                  maxLength={511}
                  spellcheck={false}
                  onInput={(event) => setForm('ws_url', event.currentTarget.value.trim())}
                />
                <Show when={saved()?.api_key}>
                  <Switch
                    class="sm:col-span-2"
                    checked={clearKey()}
                    label={t('qwenClearKey')}
                    onChange={(value) => {
                      setClearKey(value);
                      setForm('api_key', '');
                    }}
                  />
                </Show>
                <Show when={form.enabled && !form.api_key && (clearKey() || !saved()?.api_key)}>
                  <Banner class="sm:col-span-2" message={missingWorkspace()
                    ? t('qwenDisableFirst') : t('qwenKeyRequired')} />
                </Show>
                <Switch
                  class="sm:col-span-2"
                  checked={personal()}
                  disabled={legacy()}
                  label={t('qwenPersonal')}
                  hint={t('qwenPersonalHint')}
                  onChange={switchMode}
                />
                <Show when={personal()}>
                  <VoiceSelect />
                  <Banner class="sm:col-span-2" message={t('qwenPersonalPrivacy')} />
                  <Show when={advancedOpen()}><QwenRecording /></Show>
                  <TextInput
                    full
                    type="password"
                    autocomplete="new-password"
                    autocapitalize="none"
                    spellcheck={false}
                    label={t('qwenReference')}
                    hint={saved()?.has_voiceprint ? t('qwenKeepReference') : t('qwenNewReference')}
                    value={reference()}
                    error={referenceError()}
                    onInput={(event) => setReference(event.currentTarget.value.trim())}
                  />
                </Show>
                <Show when={deletingReference()}>
                  <Switch
                    class="sm:col-span-2"
                    label={t('qwenClearReference')}
                    hint={t('qwenConfirmClear')}
                    checked={clearReference()}
                    onChange={setClearReference}
                  />
                </Show>
                <TextInput
                  full
                  label={t('llmModel')}
                  disabled={personal()}
                  error={!validModel() && t('qwenInvalidModel')}
                  maxLength={95}
                  value={form.model}
                  onInput={(event) => changeModel(event.currentTarget.value.trim())}
                />
                <SelectInput
                  label={t('qwenVad')}
                  hint={!personal() && t('qwenVadHint')}
                  disabled={personal()}
                  value={form.vad_mode}
                  onChange={(event) =>
                    setForm('vad_mode', event.currentTarget.value as QwenSettings['vad_mode'])
                  }
                >
                  <option value="semantic_vad">{t('qwenSemantic')}</option>
                  <option value="server_vad">{t('qwenServer')}</option>
                  <Show when={personal()}>
                    <option value="smart_turn_v2">smart_turn_v2</option>
                  </Show>
                </SelectInput>
              </div>
            </details>
            <Show when={wifiEdited() && dirty()}>
              <Banner message={t('qwenAdvancedWifi')} />
            </Show>
            <SavePanel
              dirty={dirty()}
              saveDisabled={!canSave()}
              saving={busy()}
              onSave={() => void save('advanced')}
              onDiscard={() => apply(saved()!, true)}
              note={t('qwenRestart')}
              saveLabel={t('qwenSaveVoice')}
            />
          </section>
        </fieldset>
        <Show when={initialDiagnostics()}>
          {(initial) => <QwenConversation initial={initial()} saving={busy()} />}
        </Show>
      </Show>
      <RestartConfirmModal
        open={confirmOpen()}
        subtitle={t('qwenRestart')}
        onClose={() => setConfirmOpen(false)}
        onConfirm={() => {
          setConfirmOpen(false);
          props.onRestartRequest();
        }}
      />
    </div>
  );

  return (
    <Show when={props.persona} fallback={<NetworkAndVoice />}>
      <Show when={saved()} fallback={
        <Show when={!busy()} fallback={t('statusLoading')}>
          <Button class="qc-tool" onClick={() => void load()}>{t('configReload')}</Button>
        </Show>
      }>
        {(base) => (
          <QwenPersonaPage voice={preview() ?? form.voice} savedVoice={base().voice}
            model={form.model} locked={personal() || !validModel()} disabled={busy() || profileSaving()}
            changed={cardChanged()} onSelect={(voice) => {
              if (!personal() && validModel() && selectable(voice)) setPreview(voice);
            }}
            onTransfer={() => { if (navigate(false, true)) window.location.hash = '#qwen'; }}
            onDirty={setProfileDirty} onSaving={setProfileSaving} />
        )}
      </Show>
    </Show>
  );
};
