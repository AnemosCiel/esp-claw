import { batch, createEffect, createSignal, For, onCleanup, onMount, Show, type Component } from 'solid-js';
import { createStore } from 'solid-js/store';
import { saveQwenWifi, scanQwenWifi, type QwenWifiSettings } from '../../api/client';
import { Banner } from '../../components/ui/Banner';
import { Button } from '../../components/ui/Button';
import { TextInput } from '../../components/ui/FormField';
import { currentLocale, t } from '../../i18n';
import { appStatus, configGeneration, deviceConnected, reloadStatus } from '../../state/config';
import { useDirtyTracker } from '../../state/dirty';
import { TesseractCanvas } from './RhodesCanvasVisuals';

type Network = { ssid: string; secure: boolean; rssi: number };

const bytes = (value: string) => new TextEncoder().encode(value).length;
const validText = (value: string) => !/[\x00-\x1f\x7f\ud800-\udfff]/u.test(value);
const validName = (name: string, max: number) => !!name && validText(name) && bytes(name) <= max;
const validPassword = (password: string) => validText(password) && bytes(password) >= 8 && bytes(password) <= 63;

function isNetwork(value: unknown): value is Network {
  if (!value || typeof value !== 'object') return false;
  const network = value as Partial<Network>;
  return (
    typeof network.ssid === 'string' &&
    validName(network.ssid, 31) &&
    typeof network.secure === 'boolean' &&
    typeof network.rssi === 'number' &&
    Number.isInteger(network.rssi) &&
    network.rssi >= -127 &&
    network.rssi <= 0
  );
}

const ip = (value: string | undefined) => (value && value !== '0.0.0.0' ? value : '—');

export const RhodesWifiView: Component<{
  onRestartRequest: (wifiChange?: boolean) => void;
}> = (props) => {
  const zh = () => currentLocale() === 'zh-cn';
  const generation = configGeneration();
  const secure = window.location.protocol === 'https:';
  const available = () => secure && !!appStatus()?.qwen_state && appStatus()?.qwen_https === true;
  const extended = () => appStatus()?.qwen_wifi_modes === true;
  const voiceActive = () => appStatus()?.qwen_state === 'ready' || appStatus()?.qwen_state === 'connecting';
  const connectedSsid = () => appStatus()?.wifi_ssid?.trim() || '';
  const connectedHasPassword = () => appStatus()?.wifi_has_password === true;
  const isConnected = () => appStatus()?.wifi_connected === true;

  const [form, setForm] = createStore({ ssid: '', password: '' });
  const [userTouchedSsid, setUserTouchedSsid] = createSignal(false);
  const [scanning, setScanning] = createSignal(false);
  const [networks, setNetworks] = createSignal<Network[]>();
  const [scanFailed, setScanFailed] = createSignal(false);
  const [saving, setSaving] = createSignal(false);
  const [refreshing, setRefreshing] = createSignal(false);
  const [error, setError] = createSignal('');
  const [clock, setClock] = createSignal(new Date());

  let disposed = false;
  let autoScanned = false;

  const mayScan = () =>
    !disposed &&
    generation === configGeneration() &&
    available() &&
    extended() &&
    !voiceActive() &&
    !appStatus()?.readonly_reason;

  const scan = async () => {
    if (scanning() || !mayScan()) return;
    setScanning(true);
    setScanFailed(false);
    setError('');
    try {
      await reloadStatus();
      if (!mayScan()) return;
      const reply = await scanQwenWifi();
      if (!mayScan()) return;
      if (!Array.isArray(reply.networks)) throw new Error();
      setNetworks(reply.networks.filter(isNetwork).slice(0, 12));
    } catch {
      if (mayScan()) setScanFailed(true);
    } finally {
      if (!disposed) setScanning(false);
    }
  };

  onMount(() => {
    const timer = window.setInterval(() => setClock(new Date()), 1000);
    onCleanup(() => {
      disposed = true;
      window.clearInterval(timer);
    });
  });

  // Pre-fill connected SSID once status arrives unless user already edited SSID.
  createEffect(() => {
    const current = connectedSsid();
    if (current && !userTouchedSsid() && form.ssid !== current) {
      setForm('ssid', current);
    }
  });

  // Auto-scan nearby 2.4 GHz Wi-Fi once when the view opens and device is idle.
  createEffect(() => {
    if (!autoScanned && mayScan() && !scanning()) {
      autoScanned = true;
      void scan();
    }
  });

  const viewingConnected = () => isConnected() && !!connectedSsid() && form.ssid === connectedSsid();
  const showingSavedDots = () => viewingConnected() && connectedHasPassword() && !form.password;
  const edited = () => (userTouchedSsid() && form.ssid !== connectedSsid()) || !!form.password;
  useDirtyTracker('basic', edited);

  const canConnect = () =>
    available() &&
    !saving() &&
    !scanning() &&
    validName(form.ssid, 31) &&
    (!form.password || validPassword(form.password)) &&
    (!viewingConnected() || !!form.password);

  const dropdownNetworks = () => {
    const list = networks() ?? [];
    const cur = connectedSsid();
    if (cur && isConnected() && !list.some((n) => n.ssid === cur)) {
      return [{ ssid: cur, secure: connectedHasPassword(), rssi: 0 }, ...list];
    }
    return list;
  };

  const pickSsid = (nextSsid: string) => {
    setUserTouchedSsid(true);
    setForm({
      ssid: nextSsid,
      password: '',
    });
  };

  const connect = async () => {
    if (!canConnect()) return;
    setSaving(true);
    setError('');
    try {
      const status = await reloadStatus();
      if (generation !== configGeneration() || !status.qwen_state || status.qwen_https !== true) return;
      const payload: QwenWifiSettings = { wifi_ssid: form.ssid, wifi_password: form.password };
      const reply = await saveQwenWifi(payload);
      if (reply.ok !== true) throw new Error(t('qwenWifiError'));
      if (generation !== configGeneration()) return;
      batch(() => {
        setForm({ ssid: '', password: '' });
        setError('');
      });
      props.onRestartRequest(true);
    } catch {
      if (!disposed) setError(t('qwenWifiError'));
    } finally {
      if (!disposed) setSaving(false);
    }
  };

  const refreshStatus = async () => {
    if (refreshing()) return;
    setRefreshing(true);
    try {
      await reloadStatus();
    } finally {
      if (!disposed) setRefreshing(false);
    }
  };

  const dateStr = () => {
    const d = clock();
    return `${d.getFullYear()} / ${String(d.getMonth() + 1).padStart(2, '0')} / ${String(d.getDate()).padStart(2, '0')}`;
  };
  const hhmm = () => {
    const d = clock();
    return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`;
  };
  const secs = () => String(clock().getSeconds()).padStart(2, '0');

  return (
    <section class="rh-view rh-wifi-view">
      <header class="qc-hud rh-hud">
        <div class="rh-hud-left">
          <h1>
            RHODES ISLAND <span>//</span> {zh() ? 'WI-FI 无线维护控制台' : 'WI-FI MAINTENANCE CONSOLE'}
          </h1>
          <span
            class="qc-protocol rh-protocol-pill"
            classList={{ 'qc-connected': deviceConnected() && available() }}
          >
            {secure ? 'HTTPS' : 'HTTP'} · {deviceConnected() ? t('qwenDeviceOnline') : t('qwenDeviceOffline')}
          </span>
        </div>

        <div class="rh-hud-right">
          <div class="rh-hud-telemetry" aria-hidden="true">
            <div class="rh-hud-cell">
              <span class="rh-hud-k">STA IPv4</span>
              <span class="rh-hud-v rh-v-cyan">{ip(appStatus()?.ip)}</span>
            </div>
            <div class="rh-hud-cell">
              <span class="rh-hud-k">WIFI MODE</span>
              <span class="rh-hud-v rh-v-gold">{appStatus()?.wifi_mode?.toUpperCase() || '—'}</span>
            </div>
            <div class="rh-hud-cell">
              <span class="rh-hud-k">SOFTAP</span>
              <span class="rh-hud-v">
                {appStatus()?.ap_active ? appStatus()?.ap_ssid || 'ACTIVE' : 'OFF'}
              </span>
            </div>
          </div>
        </div>
      </header>

      <div class="rh-wifi-grid">
        {/* Left Column: Clock + Glowing 3D Rotating Wireframe Cube + Link Telemetry + SoftAP */}
        <div class="rh-wifi-left">
          <div class="rh-clock-hero">
            <div class="rh-clock-ring" classList={{ 'rh-clock-online': !!appStatus()?.wifi_connected }}>
              <span class="rh-clock-ring-top">WI-FI</span>
              <strong class="rh-clock-ring-val">{appStatus()?.wifi_mode?.toUpperCase() || 'STA'}</strong>
            </div>
            <div class="rh-clock-meta">
              <span class="rh-clock-date">
                {dateStr()} · {zh() ? '本地终端时钟' : 'LOCAL CLOCK'}
              </span>
              <div class="rh-clock-digits">
                <span class="rh-clock-hm">{hhmm()}</span>
                <span class="rh-clock-sec">{secs()}</span>
              </div>
              <p class="rh-clock-sub">
                {appStatus()?.wifi_connected
                  ? zh()
                    ? '路由器局域网已连通 · 无线链路正常'
                    : 'Router LAN connected · link healthy'
                  : zh()
                    ? '尚未连入路由器 · 请在右侧扫描或填入 Wi-Fi'
                    : 'Router offline · scan or enter Wi-Fi on the right'}
              </p>
            </div>
          </div>

          <TesseractCanvas online={!!appStatus()?.wifi_connected} />

          <section class="rh-telemetry-box rh-wifi-telemetry">
            <div class="rh-telemetry-head">
              WI-FI LINK TELEMETRY // {t(appStatus()?.wifi_connected ? 'statusOnline' : 'statusOffline')}
            </div>
            <div class="rh-metric-grid">
              <div class="qc-metric">
                <span>{t('qwenRouterAddress')}</span>
                <code>{ip(appStatus()?.ip)}</code>
              </div>
              <div class="qc-metric">
                <span>{t('sysInfoMode')}</span>
                <code>{appStatus()?.wifi_mode?.toUpperCase() || '—'}</code>
              </div>
              <div class="qc-metric">
                <span>{t('qwenHotspotAddress')}</span>
                <code>{appStatus()?.ap_active ? ip(appStatus()?.ap_ip) : t('qwenInactive')}</code>
              </div>
            </div>
            <p class="qc-note">
              {zh()
                ? '配网默认沿用设备当前热点策略并保持稳定接入，已简化隐藏 4 模式下拉框。'
                : 'Uses the device default hotspot policy without complex mode selectors.'}
            </p>
          </section>

          <section class="rh-softap-card">
            <div class="rh-softap-info">
              <span class="rh-softap-k">LOCAL SOFTAP // {zh() ? '本地维护热点' : 'LOCAL HOTSPOT'}</span>
              <h3>{zh() ? '本地直连热点' : 'Local Maintenance AP'}</h3>
              <p class="rh-softap-addr">
                {appStatus()?.ap_active
                  ? `${appStatus()?.ap_ssid || 'ESP-Claw AP'} · ${ip(appStatus()?.ap_ip)}`
                  : zh()
                    ? '当前未开启本地维护热点'
                    : 'Maintenance AP currently inactive'}
              </p>
            </div>
            <div class="rh-softap-badge" classList={{ 'rh-softap-on': !!appStatus()?.ap_active }}>
              <strong>{appStatus()?.ap_active ? 'AP ON' : 'AP OFF'}</strong>
              <span>{appStatus()?.ap_active ? (zh() ? '热点已开启' : 'Active') : zh() ? '未启用' : 'Inactive'}</span>
            </div>
          </section>
        </div>

        {/* Right Column: 01 Scan + 02 Simplified Provision + 03 Maintenance & Reboot */}
        <div class="rh-wifi-right">
          <Show
            when={available()}
            fallback={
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
                    href={'https://' + window.location.hostname + '/#wifi'}
                    rel="noreferrer"
                  >
                    <span>{t('qwenOpenHttps')}</span>
                    <span>HTTPS ▶</span>
                  </a>
                </Show>
              </section>
            }
          >
            <Banner kind="error" message={error()} />

            {/* Card 01: Unified Wi-Fi Scan Dropdown + Connected Status + Provisioning */}
            <section class="qc-panel rh-card-cyan rh-provision-panel">
              <div class="rh-panel-head">
                <div>
                  <span class="rh-mono-eyebrow">01 // {zh() ? '无线网络接入与热点选择' : 'WI-FI SCAN & PROVISIONING'}</span>
                  <h2>{zh() ? '无线接入配网' : 'Wi-Fi Connection'}</h2>
                </div>
                <Show
                  when={isConnected()}
                  fallback={<span class="rh-badge-cyan">DHCP AUTO</span>}
                >
                  <span class="rh-badge-connected">● {zh() ? '已连接' : 'CONNECTED'}</span>
                </Show>
              </div>

              <Show when={isConnected()}>
                <div class="rh-wifi-connected-bar">
                  <div class="rh-wifi-connected-meta">
                    <span>{zh() ? '当前已连接 WI-FI' : 'CURRENTLY CONNECTED'}</span>
                    <strong>{connectedSsid() || ip(appStatus()?.ip)}</strong>
                  </div>
                  <span class="rh-badge-connected">{ip(appStatus()?.ip)}</span>
                </div>
              </Show>

              <fieldset class="qc-config" disabled={saving()}>
                <Show when={extended()}>
                  <div class="rh-wifi-select-row">
                    <select
                      class="rh-wifi-select"
                      aria-label={zh() ? '选择附近 Wi-Fi 热点' : 'Select nearby Wi-Fi network'}
                      disabled={saving() || scanning()}
                      value={dropdownNetworks().some((n) => n.ssid === form.ssid) ? form.ssid : ''}
                      onChange={(event) => {
                        const picked = event.currentTarget.value;
                        if (picked) pickSsid(picked);
                      }}
                    >
                      <option value="">
                        {scanning()
                          ? zh()
                            ? '正在扫描附近 2.4 GHz Wi-Fi…'
                            : 'Scanning nearby 2.4 GHz Wi-Fi…'
                          : dropdownNetworks().length
                            ? zh()
                              ? `— 下拉选择附近 Wi-Fi（共 ${dropdownNetworks().length} 个）—`
                              : `— Pick nearby Wi-Fi (${dropdownNetworks().length}) —`
                            : zh()
                              ? '— 点击右侧扫描附近 Wi-Fi 或在下方手动输入 —'
                              : '— Click Scan or type SSID below —'}
                      </option>
                      <For each={dropdownNetworks()}>
                        {(network) => (
                          <option value={network.ssid}>
                            {network.ssid}
                            {isConnected() && network.ssid === connectedSsid()
                              ? zh()
                                ? '（已连接）'
                                : ' (Connected)'
                              : ''}
                            {network.rssi < 0
                              ? ` · ${network.secure ? t('qwenLocked') : t('qwenOpen')} · ${network.rssi} dBm`
                              : ''}
                          </option>
                        )}
                      </For>
                    </select>
                    <Button
                      class="qc-tool rh-btn-outline-gold"
                      disabled={saving() || scanning() || voiceActive()}
                      onClick={() => void scan()}
                    >
                      {scanning() ? t('qwenScanning') : `↻ ${t('qwenScan')}`}
                    </Button>
                  </div>

                  <Show when={voiceActive() || scanFailed() || networks()?.length === 0}>
                    <div class="rh-scan-status" role="status">
                      {voiceActive()
                        ? zh()
                          ? '当前正在语音对话中，待机后可点击「扫描附近网络」刷新热点列表。'
                          : t('qwenScanBusy')
                        : scanFailed()
                          ? t('qwenScanError')
                          : t('qwenScanEmpty')}
                    </div>
                  </Show>
                </Show>

                <TextInput
                  fieldClass="qc-entry"
                  label={t('wifiSsid')}
                  value={form.ssid}
                  spellcheck={false}
                  autocapitalize="none"
                  placeholder={zh() ? '输入或从上方下拉框选择 Wi-Fi' : 'Enter or select Wi-Fi SSID'}
                  onInput={(event) => {
                    setUserTouchedSsid(true);
                    setForm('ssid', event.currentTarget.value);
                  }}
                  error={!!form.ssid && !validName(form.ssid, 31) && t('qwenSsidLength')}
                />
                <TextInput
                  fieldClass={showingSavedDots() ? 'qc-entry rh-pw-saved' : 'qc-entry'}
                  label={t('wifiPassword')}
                  type="password"
                  autocomplete="new-password"
                  value={form.password}
                  hint={
                    showingSavedDots()
                      ? zh()
                        ? '已保存当前 Wi-Fi 密码（原点隐藏）。如需更换网络或修改密码，请直接输入新密码。'
                        : 'Saved password hidden. Enter a new password to change.'
                      : t('qwenPasswordHint')
                  }
                  placeholder={
                    showingSavedDots()
                      ? '••••••••'
                      : zh()
                        ? '开放网络可留空 · 至少 8 位密码'
                        : 'Blank for open network · min 8 chars'
                  }
                  onInput={(event) => setForm('password', event.currentTarget.value)}
                />
                <p class="qc-note">{t('qwenWifiNotice')}</p>
                <Button class="qc-apply rh-cta-yellow" disabled={!canConnect()} onClick={() => void connect()}>
                  <span>
                    {viewingConnected() && !form.password
                      ? zh()
                        ? '当前已连接此 Wi-Fi（切换网络或修改密码后可保存）'
                        : 'Already connected to this Wi-Fi'
                      : zh()
                        ? '保存并连接 Wi-Fi（自动重启生效）'
                        : 'Save & connect Wi-Fi (restarts device)'}
                  </span>
                  <span>{viewingConnected() && !form.password ? 'CONNECTED ✓' : 'CONNECT ▶'}</span>
                </Button>
              </fieldset>
            </section>

            {/* Card 02: Maintenance, Security Certificate & Reboot */}
            <section class="rh-maint-panel">
              <div class="rh-hazard-bar" aria-hidden="true" />
              <div class="rh-maint-inner">
                <div class="rh-maint-info">
                  <span class="rh-mono-eyebrow">02 // {zh() ? '系统维护与安全证书' : 'SYSTEM & TLS'}</span>
                  <h2>{zh() ? '设备维护与重启' : 'Device Maintenance'}</h2>
                  <p class="qc-note">{t('qwenVerify')}</p>
                </div>
                <div class="rh-maint-actions">
                  <button
                    type="button"
                    class="rh-reboot-tile"
                    disabled={saving()}
                    onClick={() => props.onRestartRequest(false)}
                  >
                    <span class="rh-reboot-k">DEVICE CONTROL</span>
                    <strong>{t('sysInfoRestart')}</strong>
                    <span class="rh-reboot-sub">{zh() ? '安全热重启并自动重连' : 'Safe reboot & auto-reconnect'}</span>
                  </button>
                  <Button
                    class="qc-tool rh-btn-outline-gold"
                    disabled={refreshing()}
                    onClick={() => void refreshStatus()}
                  >
                    {refreshing() ? t('statusLoading') : `↻ ${t('sysInfoReload')}`}
                  </Button>
                </div>
              </div>
            </section>
          </Show>
        </div>
      </div>
    </section>
  );
};
