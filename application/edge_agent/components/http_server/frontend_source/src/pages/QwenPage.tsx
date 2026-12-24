import { batch, createEffect, createMemo, createSignal, onCleanup, onMount, Show, type Component } from 'solid-js';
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
import { currentLocale, t } from '../i18n';
import { appStatus, configGeneration, deviceConnected, reloadStatus } from '../state/config';
import { useDirtyTracker } from '../state/dirty';
import { QwenConversation, validDiagnostics } from './QwenConversation';
import { createWifiConfig, QwenWifi } from './QwenWifi';
import './QwenPage.css';
import { QwenPersonaPage } from './QwenPersonaPage';
import { QwenLiveSettings, idleChoices, savedIdle, validCustomVoice, validDefaultCity } from './QwenLiveSettings';

const stateLabels = {
  disabled: 'qwenDisabled',
  unconfigured: 'qwenMissing',
  connecting: 'qwenConnecting',
  ready: 'qwenReady',
  error: 'qwenError',
  standby: 'qwenStandby',
  sleeping: 'qwenSleeping',
} as const;

const omniDefaults = {
  model: 'qwen3.8-omni-flash-realtime', voice: 'Momo', vad_mode: 'semantic_vad',
} as const;

const realtimePath = '/api-ws/v1/realtime';
const modelQuery = '?model=' + omniDefaults.model;
const placeholders = new Set([
  'workspaceid', 'workspace-id', 'your-workspace-id', 'yourworkspaceid', 'workspace', 'trial', 'example', 'ws-example',
  'your-workspaceid', 'your-workspace', 'workspace-id-here', 'ws-trial',
]);
function modelEndpoint(input: string) {
  if (import.meta.env.MODE === 'realtime' && /^[a-zA-Z0-9-]{1,63}$/.test(input))
    input += '.cn-beijing.maas.aliyuncs.com';
  const match = /^(wss:\/\/)?(([a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?)\.cn-beijing\.maas\.aliyuncs\.com)(.*)$/.exec(input);
  if (!match || !match[3] || placeholders.has(match[3].toLowerCase())) return '';
  const tail = match[4];
  if (tail && (!match[1] || ![realtimePath, modelQuery, realtimePath + modelQuery].includes(tail))) return '';
  return 'wss://' + match[2] + realtimePath + modelQuery;
}

// A disabled device may retain its previous endpoint, never an arbitrary pasted URL.
function inactiveEndpoint(savedUrl: string) {
  const previous = /^wss:\/\/(dashscope(?:-intl)?\.aliyuncs\.com|[a-zA-Z0-9-]{1,63}\.ap-southeast-1\.maas\.aliyuncs\.com)\/api-ws\/v1\/realtime(?:\?model=[a-zA-Z0-9._-]+)?$/.exec(savedUrl);
  return 'wss://' + (previous?.[1] || 'dashscope.aliyuncs.com') + realtimePath + modelQuery;
}

const validId = (value: string, limit: number) =>
  value.length <= limit && /^[a-zA-Z0-9][a-zA-Z0-9._-]*$/.test(value);
const runtimeModel = () => {
  const model = appStatus()?.qwen_model;
  return typeof model === 'string' && (!model || validId(model, 95)) ? model : undefined;
};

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
                {appStatus()?.qwen_reason}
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
  const selectable = (voice: string) => ['Momo', 'Tina', 'Cici'].includes(voice);
  const draftFor = ({ enabled, ws_url, voice, vad_mode }: QwenResponse) => ({
    enabled, model: omniDefaults.model, ws_url: modelEndpoint(ws_url),
    voice: selectable(voice) ? voice : omniDefaults.voice,
    vad_mode: vad_mode === 'server_vad' ? vad_mode : omniDefaults.vad_mode,
  });
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal('');
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const dirty = createMemo(() => {
    const base = saved();
    if (!base) return false;
    const initial = draftFor(base);
    return (
      clearKey() ||
      !!form.api_key ||
      form.enabled !== base.enabled ||
      form.ws_url !== initial.ws_url ||
      form.model !== initial.model ||
      form.voice !== initial.voice ||
      (import.meta.env.MODE === 'realtime' && form.idle_seconds !== savedIdle(base.idle_seconds)) ||
      (import.meta.env.MODE === 'realtime' && form.default_city !== (base.default_city ?? '')) ||
      (import.meta.env.MODE === 'realtime' && form.custom_voice !== (base.custom_voice ?? '')) ||
      form.vad_mode !== initial.vad_mode
    );
  });
  const [profileDirty, setProfileDirty] = createSignal(false);
  const [profileSaving, setProfileSaving] = createSignal(false);
  const [preview, setPreview] = createSignal<string>();
  const cardChanged = () => preview() !== undefined && preview() !== form.voice;
  useDirtyTracker('qwen', () => dirty() || wifiEdited() || profileDirty() || cardChanged());

  const endpoint = () => modelEndpoint(form.ws_url);
  const invalidAddress = () => !!form.ws_url && !endpoint();
  const changedHost = () => endpoint() !== modelEndpoint(saved()?.ws_url ?? '');
  const needsKey = () => !!saved()?.api_key && changedHost() && !clearKey() && !form.api_key;
  const setEndpoint = (value: string) => {
    const next = value.trim();
    if (endpoint() && endpoint() !== modelEndpoint(next)) setForm('api_key', '');
    setForm('ws_url', next);
  };
  const validMode = () => form.model === omniDefaults.model && selectable(form.voice) &&
    (import.meta.env.MODE !== 'realtime' || validDefaultCity(form.default_city ?? '')) &&
    (import.meta.env.MODE !== 'realtime' || validCustomVoice(form.custom_voice ?? '')) &&
    (import.meta.env.MODE !== 'realtime' || idleChoices.includes(form.idle_seconds ?? 0)) &&
    (form.vad_mode === 'semantic_vad' || form.vad_mode === 'server_vad');

  const apply = (settings: QwenResponse, keepWifi = false) =>
    batch(() => {
      setSaved(settings);
      if (!keepWifi) wifi.reset();
      // The read mask is a placeholder only. Never post it as a replacement.
      setForm({ ...draftFor(settings), api_key: '' });
      if (import.meta.env.MODE === 'realtime') setForm('idle_seconds', savedIdle(settings.idle_seconds));
      if (import.meta.env.MODE === 'realtime') setForm('default_city', settings.default_city ?? '');
      if (import.meta.env.MODE === 'realtime') setForm('custom_voice', settings.custom_voice ?? '');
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
    if (transfer && (!voice || !selectable(voice) || !cardChanged())) return false;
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

  const hotSave = () => import.meta.env.MODE === 'realtime' && saved()?.restart_required === false &&
    !!saved()?.running_voice && form.enabled && saved()?.enabled && !showWifi() && !changedHost() &&
    !form.api_key && !clearKey() && saved()?.model === form.model;
  const actionLabel = (id: 'qwenQuickStart') => hotSave()
    ? (currentLocale() === 'zh-cn' ? '保存，下次唤醒生效' : 'Save for next wake') : t(id);
  const canStart = () =>
    validMode() && !clearKey() && !needsKey() && !!endpoint() &&
    !!(form.api_key || saved()?.api_key) && (!showWifi() || (wifi.router() && !!wifi.payload()));
  const canSave = () =>
    dirty() && !wifiEdited() && validMode() && !needsKey() && !invalidAddress() &&
    (!!endpoint() || (!form.enabled && !form.api_key));

  const save = async (mode: 'start' | 'wifi' | 'advanced') => {
    if (import.meta.env.MODE === 'realtime' && mode === 'start' && hotSave()) mode = 'advanced';
    if (busy() || profileSaving() || wifi.scanning() || !saved()) return;
    if (mode === 'start' && !canStart()) return;
    if (mode === 'wifi' && (!wifi.payload() || dirty())) return;
    if (mode === 'advanced' && !canSave()) return;
    if (import.meta.env.MODE === 'realtime' && mode !== 'wifi' && form.custom_voice &&
        endpoint().toLowerCase() !== modelEndpoint(saved()!.ws_url).toLowerCase() &&
        !window.confirm(currentLocale() === 'zh-cn'
          ? '模型主机已更换，请确认复刻音色 ID 属于新业务空间。继续保存吗？'
          : 'The model host changed. Does the voice ID belong to the new workspace? Continue saving?')) return;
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
      if (import.meta.env.MODE === 'realtime') setForm('default_city', form.default_city?.trim() ?? '');
      const result = await saveQwenSettings(
        { ...form, ws_url: endpoint() || inactiveEndpoint(saved()!.ws_url), enabled: mode === 'start' || form.enabled },
        clearKey(),
      );
      if (generation !== configGeneration()) return;
      if (result.model !== form.model ||
          (import.meta.env.MODE === 'realtime' && savedIdle(result.idle_seconds) !== form.idle_seconds) ||
          (import.meta.env.MODE === 'realtime' && (result.default_city ?? '') !== form.default_city) ||
          (import.meta.env.MODE === 'realtime' && (result.custom_voice ?? '') !== form.custom_voice) ||
          result.voice !== form.voice || result.vad_mode !== form.vad_mode)
        throw new Error(t('qwenSaveError'));
      if (mode === 'start' && (result.enabled !== true || !result.api_key || result.recovery_required))
        throw new Error(t('qwenSaveError'));
      apply(result);
      if (import.meta.env.MODE === 'realtime' && mode === 'advanced' && result.restart_required === false) return;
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
      error={!selectable(form.voice) && t('qwenInvalidVoice')}
      onChange={(event) => setForm('voice', event.currentTarget.value)}
    >
      <option value="Momo">{t('qwenMomo')}</option>
      <option value="Cici">{t('qwenCici')}</option>
      <option value="Tina">{t('qwenTina')}</option>
    </SelectInput>
  );

  const VoiceSection = import.meta.env.MODE === 'realtime' ? () => (
    <QwenLiveSettings saved={saved()!} idle={form.idle_seconds} onIdle={(value) => setForm('idle_seconds', value)}
      defaultCity={form.default_city ?? ''} onCity={(value) => setForm('default_city', value)}
      customVoice={form.custom_voice ?? ''} onVoiceId={(value) => setForm('custom_voice', value)}
      endpoint={endpoint()} entered={form.ws_url} apiKey={form.api_key} changedHost={changedHost()} clearKey={clearKey()}>
      <VoiceSelect />
    </QwenLiveSettings>
  ) : VoiceSelect;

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
            <TextInput
              fieldClass="qc-entry"
              label={t('qwenUrl')}
              hint={t('qwenUrlHint')}
              error={invalidAddress() ? t('qwenUrlInvalid')
                : !endpoint() && (form.enabled || !!form.api_key || !!saved()?.api_key) && t('qwenUrlRequired')}
              value={form.ws_url}
              autocomplete="off"
              spellcheck={false}
              autocapitalize="none"
              onInput={(event) => setEndpoint(event.currentTarget.value)}
            />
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
              onInput={(event) => setForm('api_key', event.currentTarget.value.trim())}
            />
            <VoiceSection />
            <p class="qc-note">{t('qwenInterrupt')}</p>
            <Show when={showWifi() && wifi.router()}>
              <p class="qc-note">{t('qwenCombinedSave')}</p>
            </Show>
            <Button class="qc-apply" disabled={busy() || wifi.scanning() ||
              (import.meta.env.MODE === 'realtime' && hotSave() ? !canSave() : !canStart())}
              onClick={() => void save('start')}>
              <span>{(import.meta.env.MODE === 'realtime' ? actionLabel : t)('qwenQuickStart')}</span><span>START ›</span>
            </Button>
            <details>
              <summary class="qc-summary">{t('qwenAdvanced')}</summary>
              <div class="qc-advanced">
                <Switch
                  class="sm:col-span-2"
                  checked={form.enabled}
                  label={t('qwenEnable')}
                  onChange={(value) => setForm('enabled', value)}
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
                  <Banner class="sm:col-span-2" message={!endpoint()
                    ? t('qwenDisableFirst') : t('qwenKeyRequired')} />
                </Show>
                <SelectInput
                  label={t('qwenVad')}
                  hint={t('qwenVadHint')}
                  value={form.vad_mode}
                  onChange={(event) =>
                    setForm('vad_mode', event.currentTarget.value as QwenSettings['vad_mode'])
                  }
                >
                  <option value="semantic_vad">{t('qwenSemantic')}</option>
                  <option value="server_vad">{t('qwenServer')}</option>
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
            disabled={busy() || profileSaving()}
            changed={cardChanged()} onSelect={(voice) => {
              if (selectable(voice)) setPreview(voice);
            }}
            onTransfer={() => { if (navigate(false, true)) window.location.hash = '#qwen'; }}
            onDirty={setProfileDirty} onSaving={setProfileSaving} />
        )}
      </Show>
    </Show>
  );
};
