import { batch, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import { scanQwenWifi, type QwenWifiSettings } from '../api/client';
import { Button } from '../components/ui/Button';
import { SelectInput, TextInput } from '../components/ui/FormField';
import { Switch } from '../components/ui/Switch';
import { t } from '../i18n';
import { appStatus, configGeneration, reloadStatus } from '../state/config';

type WifiMode = 'keep' | 'sta' | 'apsta' | 'ap';
type Network = { ssid: string; secure: boolean; rssi: number };
const bytes = (value: string) => new TextEncoder().encode(value).length;
const validText = (value: string) => !/[\x00-\x1f\x7f\ud800-\udfff]/u.test(value);
const validName = (name: string, max: number) =>
  !!name && validText(name) && bytes(name) <= max;
const validPassword = (password: string) =>
  validText(password) && bytes(password) >= 8 && bytes(password) <= 63;

function isNetwork(value: unknown): value is Network {
  if (!value || typeof value !== 'object') return false;
  const network = value as Partial<Network>;
  return typeof network.ssid === 'string' && validName(network.ssid, 31) &&
    typeof network.secure === 'boolean' && typeof network.rssi === 'number' &&
    Number.isInteger(network.rssi) && network.rssi >= -127 && network.rssi <= 0;
}

const blank = {
  mode: 'keep' as WifiMode, ssid: '', password: '', apName: '', apPassword: '', confirmed: false,
};

export function createWifiConfig() {
  const [form, setForm] = createStore({ ...blank });
  const [editing, setEditing] = createSignal(false);
  const [scanning, setScanning] = createSignal(false);
  const [networks, setNetworks] = createSignal<Network[]>();
  const [failed, setFailed] = createSignal(false);
  const generation = configGeneration();
  let disposed = false;
  onCleanup(() => { disposed = true; });

  const extended = () => appStatus()?.qwen_wifi_modes === true;
  const router = () => form.mode !== 'ap';
  const hotspot = () => form.mode === 'ap' || form.mode === 'apsta';
  const edited = () => !!(form.ssid || form.password || form.apName || form.apPassword || form.mode !== 'keep');
  const visible = () => editing() || edited() || !appStatus()?.wifi_connected;
  const active = () => appStatus()?.qwen_state === 'ready' || appStatus()?.qwen_state === 'connecting';
  const reset = () => batch(() => {
    setForm({ ...blank });
    setEditing(false);
    setNetworks(undefined);
    setFailed(false);
  });
  const changeMode = (mode: WifiMode) => batch(() => {
    setForm({ mode, confirmed: false });
    if (!router()) setForm({ ssid: '', password: '' });
    if (!hotspot()) setForm({ apName: '', apPassword: '' });
    setNetworks(undefined);
    setFailed(false);
  });

  // Build only the exact fields for this choice. In particular a hidden router
  // password must never travel with an AP-only request, or vice versa.
  const payload = (): QwenWifiSettings | undefined => {
    if (!visible() || (form.mode !== 'keep' && !extended())) return;
    if (router() && (!validName(form.ssid, 31) || (form.password && !validPassword(form.password)))) return;
    if (hotspot() && (!validName(form.apName, 32) || !validPassword(form.apPassword))) return;
    if (form.mode === 'apsta' && form.ssid === form.apName) return;
    const sta = { wifi_ssid: form.ssid, wifi_password: form.password };
    const ap = { ap_ssid: form.apName, ap_password: form.apPassword };
    switch (form.mode) {
      case 'keep': return sta;
      case 'sta': return { mode: 'sta', ...sta };
      case 'apsta': return { mode: 'apsta', ...sta, ...ap };
      case 'ap': return form.confirmed ? { mode: 'ap', ...ap, confirm_ap_only: true } : undefined;
    }
  };

  const mayScan = () => !disposed && generation === configGeneration() && visible() && router() &&
    extended() && !active() && appStatus()?.qwen_https === true && !appStatus()?.readonly_reason;
  const scan = async () => {
    if (scanning() || !mayScan()) return;
    setScanning(true);
    setNetworks(undefined);
    setFailed(false);
    try {
      await reloadStatus();
      if (!mayScan()) return;
      const reply = await scanQwenWifi();
      if (!mayScan()) return;
      if (!Array.isArray(reply.networks)) throw new Error();
      setNetworks(reply.networks.filter(isNetwork).slice(0, 12));
    } catch {
      if (mayScan()) setFailed(true);
    } finally {
      setScanning(false);
    }
  };

  return {
    form, setForm, reset, changeMode, edited, visible, extended, router, hotspot,
    active, scan, scanning, networks, failed, payload,
    toggle: () => visible() ? reset() : setEditing(true),
  };
}

type WifiProps = {
  wifi: ReturnType<typeof createWifiConfig>;
  busy: boolean;
  voiceEdited: boolean;
  onSave: () => void;
  onDiscardVoice: () => void;
};

export const QwenWifi: Component<WifiProps> = (props) => {
  const { wifi } = props;
  const { form, setForm } = wifi;
  return (
    <section class="qc-panel qc-wifi">
      <div class="qc-row">
        <h2><span>02 //</span> {t('qwenWifiTitle')}</h2>
        <Show when={appStatus()?.wifi_connected}>
          <Button class="qc-tool" onClick={wifi.toggle}>
            {wifi.visible() ? t('qwenKeepWifi') : t('qwenChangeWifi')}
          </Button>
        </Show>
        <Show when={!appStatus()?.wifi_connected && wifi.edited()}>
          <Button class="qc-tool" onClick={wifi.reset}>{t('qwenDiscardWifi')}</Button>
        </Show>
      </div>
      <Show when={wifi.visible()}>
        <Show when={wifi.extended()}>
          <SelectInput label={t('qwenWifiMode')} value={form.mode}
            onChange={(event) => wifi.changeMode(event.currentTarget.value as WifiMode)}>
            <option value="keep">{t('qwenWifiKeepMode')}</option>
            <option value="sta">{t('qwenWifiSta')}</option>
            <option value="apsta">{t('qwenWifiDual')}</option>
            <option value="ap">{t('qwenWifiAp')}</option>
          </SelectInput>
          <Show when={form.mode === 'sta'}>
            <p class="qc-warning">{t('qwenStaWarning')}</p>
          </Show>
        </Show>
        <Show when={wifi.router()}>
          <Show when={wifi.extended()}>
            <div class="qc-row">
              <Button class="qc-tool" disabled={props.busy || wifi.scanning() || wifi.active()}
                onClick={() => void wifi.scan()}>
                {wifi.scanning() ? t('qwenScanning') : t('qwenScan')}
              </Button>
              <span class="qc-note" role="status">
                {wifi.active() ? t('qwenScanBusy') : wifi.failed() ? t('qwenScanError')
                  : wifi.networks()?.length === 0 ? t('qwenScanEmpty') : ''}
              </span>
            </div>
            <Show when={wifi.networks()?.length}>
              <SelectInput label={t('qwenNearby')} value="" onChange={(event) => {
                const network = wifi.networks()?.[event.currentTarget.selectedIndex - 1];
                if (!network) return;
                setForm({ ssid: network.ssid, password: '' });
                event.currentTarget.selectedIndex = 0;
              }}>
                <option value="">{t('qwenPickWifi')}</option>
                <For each={wifi.networks()}>{(network) => (
                  <option value={network.ssid}>
                    {network.ssid} · {network.rssi} dBm · {network.secure ? t('qwenLocked') : t('qwenOpen')}
                  </option>
                )}</For>
              </SelectInput>
            </Show>
          </Show>
          <TextInput fieldClass="qc-entry" label={t('wifiSsid')} value={form.ssid}
            spellcheck={false} autocapitalize="none"
            onInput={(event) => setForm('ssid', event.currentTarget.value)}
            error={!!form.ssid && !validName(form.ssid, 31) && t('qwenSsidLength')} />
          <TextInput fieldClass="qc-entry" label={t('wifiPassword')} type="password" autocomplete="new-password"
            value={form.password} hint={t('qwenPasswordHint')}
            onInput={(event) => setForm('password', event.currentTarget.value)} />
        </Show>
        <Show when={wifi.hotspot()}>
          <TextInput fieldClass="qc-entry" label={t('qwenApName')} value={form.apName}
            spellcheck={false} autocapitalize="none"
            onInput={(event) => setForm({ apName: event.currentTarget.value, confirmed: false })}
            error={!!form.apName && (!validName(form.apName, 32) ? t('qwenApNameError')
              : wifi.router() && form.apName === form.ssid && t('qwenApConflict'))} />
          <TextInput fieldClass="qc-entry" label={t('qwenApPassword')} type="password"
            autocomplete="new-password" value={form.apPassword} hint={t('qwenApPasswordHint')}
            onInput={(event) => setForm({ apPassword: event.currentTarget.value, confirmed: false })} />
          <Show when={!wifi.router()}>
            <p class="qc-warning">{t('qwenApWarning')}</p>
            <Switch label={t('qwenConfirmAp')} checked={form.confirmed}
              onChange={(checked) => setForm('confirmed', checked)} />
          </Show>
        </Show>
        <p class="qc-note">{t('qwenWifiNotice')}</p>
        <Show when={!props.voiceEdited} fallback={
          <div class="qc-row">
            <span class="qc-note">{t('qwenWifiDraft')}</span>
            <Button class="qc-tool" onClick={props.onDiscardVoice}>{t('qwenDiscardVoice')}</Button>
          </div>
        }>
          <Button class="qc-apply" disabled={props.busy || wifi.scanning() || !wifi.payload()} onClick={props.onSave}>
            <span>{t('qwenWifiOnly')}</span><span>APPLY ›</span>
          </Button>
        </Show>
      </Show>
    </section>
  );
};
