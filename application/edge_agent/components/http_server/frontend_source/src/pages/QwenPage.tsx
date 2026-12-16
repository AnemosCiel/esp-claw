import { batch, createMemo, createSignal, onMount, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import {
  fetchQwenSettings,
  saveQwenSettings,
  saveQwenWifi,
  type QwenDiagnostics,
  type QwenResponse,
  type QwenSettings,
} from '../api/client';
import { TabShell } from '../components/layout/TabShell';
import { RestartConfirmModal } from '../components/system/RestartConfirmModal';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { StaticConfigBlock } from '../components/ui/ConfigBlocks';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { PageHeader } from '../components/ui/PageHeader';
import { SavePanel } from '../components/ui/SavePanel';
import { Switch } from '../components/ui/Switch';
import { t } from '../i18n';
import { appStatus, configGeneration, reloadStatus } from '../state/config';
import { useDirtyTracker } from '../state/dirty';
import { QwenConversation, validDiagnostics } from './QwenConversation';
import { QwenRecording } from './QwenRecording';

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
  model: 'qwen3.8-omni-flash-realtime', voice: 'Serena', vad_mode: 'server_vad',
} as const;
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

type QwenProps = { onRestartRequest: (wifiChange?: boolean) => void };

export const QwenPage: Component<QwenProps> = (props) => {
  const state = () => appStatus()?.qwen_state ?? 'standby';
  const secure = window.location.protocol === 'https:';
  return (
    <TabShell>
      <PageHeader title={t('navQwen')} description={t('qwenDescription')} />
      <div class="px-5 pt-4 space-y-3">
        <Banner kind={state() === 'ready' ? 'success' : state() === 'error' ? 'error' : 'info'}>
          <span class="font-semibold mr-3">{t('qwenRuntime')}</span>
          {t(stateLabels[state()] ?? 'qwenStandby')}
          <Show when={secure && appStatus()?.qwen_state && appStatus()?.qwen_https === true}>
            <div class="mt-1 flex min-w-0 flex-wrap items-baseline gap-x-3">
              <span class="font-semibold">{t('qwenCurrentModel')}</span>
              <code class="min-w-0 break-all">
                {runtimeModel() === undefined ? t('qwenUnknownModel') : runtimeModel() || t('qwenNoModel')}
              </code>
            </div>
          </Show>
          <Show when={state() !== 'sleeping' && appStatus()?.qwen_reason}>
            <div class="mt-1 text-xs break-words">
              {appStatus()?.qwen_reason?.startsWith('Voiceprint verification unavailable')
                ? t('qwenVoiceprintUnavailable') : appStatus()?.qwen_reason}
            </div>
          </Show>
        </Banner>
        <p class="text-sm">{t('qwenWakeGuide')}</p>
        <Show
          when={appStatus()?.qwen_https === true}
          fallback={<Banner kind="error" message={t('qwenHttpsDown')} />}
        >
          <Show when={!secure}>
            <p>{t('qwenHttpsOnly')}</p>
          </Show>
          <Banner message={t('qwenVerify')} />
          <Show when={!secure}>
            <a
              class="inline-block rounded-[var(--radius-md)] bg-[var(--color-accent)] px-4 py-3 font-semibold text-[var(--color-text-on-accent)]"
              href={'https://' + window.location.hostname + '/#qwen'}
              rel="noreferrer"
            >
              {t('qwenOpenHttps')}
            </a>
          </Show>
        </Show>
      </div>
      <Show when={secure && appStatus()?.qwen_state && appStatus()?.qwen_https === true}>
        <QwenForm onRestartRequest={props.onRestartRequest} />
      </Show>
      <div class="h-4" />
    </TabShell>
  );
};

const QwenForm: Component<QwenProps> = (props) => {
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
  const [ssid, setSsid] = createSignal('');
  const [password, setPassword] = createSignal('');
  const [changeWifi, setChangeWifi] = createSignal(false);
  const wifiEdited = () => !!(ssid() || password());
  const showWifi = () => changeWifi() || wifiEdited() || !appStatus()?.wifi_connected;
  const bytes = (value: string) => new TextEncoder().encode(value).length;
  const wifiValid = () =>
    !!ssid() && bytes(ssid()) <= 31 &&
    (!password() || (bytes(password()) >= 8 && bytes(password()) <= 63));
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
  useDirtyTracker('qwen', () => dirty() || wifiEdited());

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
  const validVoice = () => validId(form.voice, 127);
  const presets = () => personal()
    ? [audioVoice, 'longwan_v3.1', 'longanlingxi_v3.1']
    : [omniDefaults.voice, 'Tina', 'Mia'];
  const validMode = () => !referenceError() && validModel() && validVoice() &&
    (form.vad_mode === 'smart_turn_v2') === personal();

  const apply = (settings: QwenResponse) =>
    batch(() => {
      setSaved(settings);
      setSsid('');
      setPassword('');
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
  onMount(() => void load());

  const canStart = () =>
    validMode() && !clearKey() && !needsKey() && !missingWorkspace() &&
    !!(form.api_key || saved()?.api_key) && (!showWifi() || wifiValid());
  const canSave = () =>
    dirty() && !wifiEdited() && validMode() && !needsKey() && !(form.enabled && missingWorkspace());

  const save = async (mode: 'start' | 'wifi' | 'advanced') => {
    if (busy() || !saved()) return;
    if (mode === 'start' && !canStart()) return;
    if (mode === 'wifi' && (!wifiValid() || dirty())) return;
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
      if (mode !== 'advanced' && showWifi()) {
        const reply = await saveQwenWifi(ssid(), password());
        if (reply.ok !== true) throw new Error(t('qwenWifiError'));
        wifiSaved = true;
        if (generation !== configGeneration()) return;
        if (mode === 'wifi') {
          setSsid('');
          setPassword('');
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
      if (!!result.has_voiceprint !== personal() || result.model !== form.model)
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

  return (
    <>
      <div class="px-5 pt-4 space-y-3">
        <Show when={saved()?.recovery_required}>
          <Banner kind="error" message={t('qwenRecovery')} />
        </Show>
        <Banner kind="error" message={error()} />
        <Show when={!saved()}>
          <Show
            when={busy()}
            fallback={<Button onClick={() => void load()}>{t('configReload')}</Button>}
          >
            {t('statusLoading')}
          </Show>
        </Show>
      </div>
      <Show when={saved()}>
        <fieldset disabled={busy()} class="min-w-0 m-0 border-0 p-0">
          <StaticConfigBlock title="DashScope">
            <div class="grid gap-4 sm:grid-cols-2 pt-3">
              <Show when={appStatus()?.wifi_connected}>
                <Button class="sm:col-span-2" onClick={() => {
                  setChangeWifi(!showWifi());
                  setSsid('');
                  setPassword('');
                }}>
                  {showWifi() ? t('qwenKeepWifi') : t('qwenChangeWifi')}
                </Button>
              </Show>
              <Show when={showWifi()}>
                <TextInput
                  label={t('wifiSsid')}
                  value={ssid()}
                  spellcheck={false}
                  autocapitalize="none"
                  onInput={(event) => setSsid(event.currentTarget.value)}
                  error={bytes(ssid()) > 31 && t('qwenSsidLength')}
                />
                <TextInput
                  label={t('wifiPassword')}
                  type="password"
                  autocomplete="new-password"
                  value={password()}
                  hint={t('qwenPasswordHint')}
                  onInput={(event) => setPassword(event.currentTarget.value)}
                />
              </Show>
              <div class="sm:col-span-2 min-w-0 space-y-1 text-sm">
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
                <p><span class="font-semibold mr-2">{t('qwenVoice')}</span><code class="break-all">{form.voice}</code></p>
              </div>
              <Show when={!personal() && form.model.startsWith('qwen3.5-')}>
                <Button class="sm:col-span-2" onClick={() => setForm(withModel(omniDefaults.model))}>
                  {t('qwenUseDefault')}
                </Button>
              </Show>
              <TextInput
                full
                label={t('qwenWorkspace')}
                hint={t('qwenWorkspaceHint')}
                error={missingWorkspace() && t('qwenWorkspaceRequired')}
                value={workspace()?.[1] ?? ''}
                maxLength={63}
                spellcheck={false}
                autocapitalize="none"
                onInput={(event) => setWorkspace(event.currentTarget.value)}
              />
              <TextInput
                full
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
              <Show when={!legacy()} fallback={<Banner class="sm:col-span-2" message={t('qwenLegacy')} />}>
                <p class="sm:col-span-2 text-sm">
                  {form.voice === omniDefaults.voice || form.voice === audioVoice
                    ? t('qwenTuning') : t('qwenUntuned')}
                </p>
              </Show>
              <Button
                variant="primary"
                class="sm:col-span-2"
                disabled={busy() || !canStart()}
                onClick={() => void save('start')}
              >
                {t('qwenQuickStart')}
              </Button>
              <Show when={showWifi() && !dirty()}>
                <Button class="sm:col-span-2" disabled={!wifiValid()} onClick={() => void save('wifi')}>
                  {t('qwenWifiOnly')}
                </Button>
              </Show>
            </div>
          </StaticConfigBlock>
          <details onToggle={(event) => setAdvancedOpen(event.currentTarget.open)}>
            <summary class="cursor-pointer px-5 py-4 font-semibold">{t('qwenAdvanced')}</summary>
            <div class="grid gap-4 sm:grid-cols-2 px-5 pb-4">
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
                onInput={(event) => setForm(withModel(event.currentTarget.value.trim()))}
              />
              <TextInput
                label={t('qwenVoice')}
                hint={t('qwenCustomVoice')}
                error={!validVoice() && t('qwenInvalidVoice')}
                value={form.voice}
                onInput={(event) => setForm('voice', event.currentTarget.value.trim())}
              />
              <SelectInput
                label={t('qwenPresets')}
                value={presets().includes(form.voice) ? form.voice : ''}
                onChange={(event) => setForm('voice', event.currentTarget.value)}
              >
                <option value="">{t('qwenCustom')}</option>
                {/* Keep both lists mounted so mode and value can update in the same batch. */}
                <optgroup label="Omni" hidden={personal()} disabled={personal()}>
                  <option value={omniDefaults.voice}>{legacy() ? omniDefaults.voice : t('qwenSerena')}</option>
                  <option value="Tina">Tina</option>
                  <option value="Mia">{t('qwenMia')}</option>
                </optgroup>
                <optgroup label="Qwen-Audio 3.1" hidden={!personal()} disabled={!personal()}>
                  <option value={audioVoice}>{t('qwenXiaoqiao')}</option>
                  <option value="longwan_v3.1">longwan_v3.1</option>
                  <option value="longanlingxi_v3.1">longanlingxi_v3.1</option>
                </optgroup>
              </SelectInput>
              <SelectInput
                label={t('qwenVad')}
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
            <Show when={wifiEdited()}>
              <Banner message={t('qwenAdvancedWifi')} />
            </Show>
            <SavePanel
              dirty={dirty() && !wifiEdited()}
              saveDisabled={!canSave()}
              saving={busy()}
              onSave={() => void save('advanced')}
              onDiscard={() => apply(saved()!)}
              note={t('qwenRestart')}
            />
          </details>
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
    </>
  );
};
