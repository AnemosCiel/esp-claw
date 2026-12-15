import { batch, createMemo, createSignal, onMount, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import {
  fetchQwenSettings,
  saveQwenSettings,
  saveQwenWifi,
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

const stateLabels = {
  disabled: 'qwenDisabled',
  unconfigured: 'qwenMissing',
  connecting: 'qwenConnecting',
  ready: 'qwenReady',
  error: 'qwenError',
  standby: 'qwenStandby',
} as const;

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
          {t(stateLabels[state()])}
          <Show when={appStatus()?.qwen_reason}>
            <div class="mt-1 text-xs break-words">{appStatus()?.qwen_reason}</div>
          </Show>
        </Banner>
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
              class="inline-block underline font-semibold text-[var(--color-accent-soft)]"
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
  const [busy, setBusy] = createSignal(false);
  const [error, setError] = createSignal('');
  const [confirmOpen, setConfirmOpen] = createSignal(false);
  const dirty = createMemo(() => {
    const base = saved();
    if (!base) return false;
    return (
      clearKey() ||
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
      /^wss:\/\/([a-zA-Z0-9-]+)\.(cn-beijing|ap-southeast-1)\.maas\.aliyuncs\.com\//,
    );
  const setWorkspace = (value: string) => {
    const id = value.trim();
    const host = id
      ? id + '.' + (workspace()?.[2] ?? 'cn-beijing') + '.maas.aliyuncs.com'
      : 'dashscope.aliyuncs.com';
    setForm('ws_url', 'wss://' + host + '/api-ws/v1/realtime?model=' + form.model);
  };
  const needsKey = () =>
    !!saved()?.api_key &&
    !clearKey() &&
    !form.api_key &&
    form.ws_url.split('?')[0] !== saved()?.ws_url.split('?')[0];

  const missingWorkspace = () => form.model.startsWith('qwen3.8-') && !workspace();
  const useBeijing = () => {
    const model = 'qwen3.5-omni-flash-realtime';
    setForm({
      model,
      ws_url: 'wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=' + model,
      voice: 'Tina',
      vad_mode: 'server_vad',
      api_key: '',
    });
  };

  const apply = (settings: QwenResponse) =>
    batch(() => {
      setSaved(settings);
      setSsid('');
      setPassword('');
      // The read mask is a placeholder only. Never post it as a replacement.
      const { enabled, ws_url, model, voice, vad_mode } = settings;
      setForm({ enabled, ws_url, model, voice, vad_mode, api_key: '' });
      setClearKey(false);
      setError('');
    });

  const load = async () => {
    setBusy(true);
    setError('');
    try {
      const settings = await fetchQwenSettings();
      if (generation === configGeneration()) apply(settings);
    } catch (err) {
      setError((err as Error).message);
    } finally {
      setBusy(false);
    }
  };
  onMount(() => void load());

  const canStart = () =>
    !clearKey() && !needsKey() && !missingWorkspace() &&
    !!(form.api_key || saved()?.api_key) && (!showWifi() || wifiValid());

  const save = async (mode: 'start' | 'wifi' | 'advanced') => {
    if (busy() || !saved()) return;
    if (mode === 'start' && !canStart()) return;
    if (mode === 'wifi' && (!wifiValid() || dirty())) return;
    if (mode === 'advanced' && (!dirty() || needsKey() || wifiEdited())) return;
    setBusy(true);
    setError('');
    let wifiSaved = false;
    try {
      const status = await reloadStatus();
      if (generation !== configGeneration() || !status.qwen_state || status.qwen_https !== true)
        return;
      if (mode === 'start' && !canStart()) return;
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
      );
      if (generation !== configGeneration()) return;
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
              <Show when={missingWorkspace()}>
                <Banner class="sm:col-span-2">
                  {t('qwenWorkspaceRequired')}
                  <Button class="mt-2 block" onClick={useBeijing}>{t('qwenUseBeijing')}</Button>
                </Banner>
              </Show>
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
              <p class="sm:col-span-2 text-sm break-all">
                {form.model} · {form.ws_url.split('/')[2]}
              </p>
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
          <details>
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
                label={t('qwenWorkspace')}
                hint={t('qwenWorkspaceHint')}
                value={workspace()?.[1] ?? ''}
                maxLength={63}
                spellcheck={false}
                onInput={(event) => setWorkspace(event.currentTarget.value)}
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
                <Banner class="sm:col-span-2" message={t('qwenKeyRequired')} />
              </Show>
              <TextInput
                full
                label={t('llmModel')}
                maxLength={95}
                value={form.model}
                onInput={(event) => setForm('model', event.currentTarget.value.trim())}
              />
              <TextInput
                label={t('qwenVoice')}
                maxLength={63}
                value={form.voice}
                onInput={(event) => setForm('voice', event.currentTarget.value.trim())}
              />
              <SelectInput
                label={t('qwenVad')}
                value={form.vad_mode}
                onChange={(event) =>
                  setForm('vad_mode', event.currentTarget.value as QwenSettings['vad_mode'])
                }
              >
                <option value="semantic_vad">{t('qwenSemantic')}</option>
                <option value="server_vad">{t('qwenServer')}</option>
              </SelectInput>
            </div>
            <Show when={wifiEdited()}>
              <Banner message={t('qwenAdvancedWifi')} />
            </Show>
            <SavePanel
              dirty={dirty() && !wifiEdited()}
              saving={busy()}
              onSave={() => void save('advanced')}
              onDiscard={() => apply(saved()!)}
              note={t('qwenRestart')}
            />
          </details>
        </fieldset>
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
