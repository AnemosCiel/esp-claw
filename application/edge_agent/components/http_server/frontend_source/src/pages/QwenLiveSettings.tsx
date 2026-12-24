import { createEffect, createSignal, on, onCleanup, Show, type ParentComponent } from 'solid-js';
import { fetchQwenSettings, testQwenConnection, type QwenResponse } from '../api/client';
import { Button } from '../components/ui/Button';
import { SelectInput, TextArea } from '../components/ui/FormField';
import { currentLocale, t } from '../i18n';
import { configGeneration } from '../state/config';

const messages = {
  ok: ['连接成功，已通过鉴权。', 'Connected and authenticated.'],
  busy: ['语音服务正忙，请在待机后重试。', 'Voice service is busy. Try again in standby.'],
  network: ['连接失败或超时，请检查网络。', 'Connection failed or timed out. Check your network.'],
  dns: ['域名解析失败，请检查网络与地址。', 'DNS lookup failed. Check the network and address.'],
  tls: ['安全连接失败，请检查设备时间与证书。', 'TLS failed. Check the device clock and certificate.'],
  auth: ['鉴权失败，请检查 API Key 和业务空间。', 'Authentication failed. Check the API key and workspace.'],
  quota: ['额度不足，请检查百炼账户。', 'Check the available quota in Model Studio.'],
  invalid: ['地址或密钥无效，请检查后重试。', 'Check the endpoint and key, then try again.'],
};
type Result = keyof typeof messages;
const zh = () => currentLocale() === 'zh-cn';
export const validCustomVoice = (id: string) =>
  id === '' || /^[A-Za-z][A-Za-z0-9_-]{6,254}[A-Za-z0-9]$/.test(id);
export const validDefaultCity = (city: string) =>
  !/[\x00-\x1f\x7f-\x9f\u2028\u2029\ud800-\udfff:/?#\[\]@!$&*+;=%\\"<>]/u.test(city) &&
  new TextEncoder().encode(city.trim()).length <= 63;
export const idleChoices = [10, 15, 30];
export const savedIdle = (value: number | undefined) => value ?? 15;

export const QwenLiveSettings: ParentComponent<{
  saved: QwenResponse;
  defaultCity: string;
  onCity: (city: string) => void;
  customVoice: string;
  onVoiceId: (id: string) => void;
  idle?: number;
  onIdle: (seconds: number) => void;
  endpoint: string;
  entered: string;
  apiKey: string;
  clearKey: boolean;
  changedHost: boolean;
}> = (props) => {
  const generation = configGeneration();
  const [testing, setTesting] = createSignal(false);
  const [result, setResult] = createSignal<Result>();
  const [snapshot, setSnapshot] = createSignal(props.saved);
  const [refreshing, setRefreshing] = createSignal(false);
  const [failed, setFailed] = createSignal(false);
  const canTest = () => !props.clearKey && !!props.endpoint &&
    !!(props.apiKey || (!props.changedHost && props.saved.api_key));
  let probe: AbortController | undefined;
  let mounted = true;
  onCleanup(() => { mounted = false; probe?.abort(); });
  // A result only describes the exact endpoint and credentials that were tested.
  createEffect(on(() => [props.endpoint, props.apiKey, props.clearKey, props.saved], () => {
    probe?.abort();
    probe = undefined;
    setTesting(false);
    setResult(undefined);
  }));
  const test = async () => {
    if (testing() || !canTest()) return;
    const controller = new AbortController();
    probe = controller;
    const timeout = window.setTimeout(() => controller.abort(), 6000);
    setTesting(true);
    setResult(undefined);
    let code: Result = 'network';
    try {
      const response = await testQwenConnection(controller.signal, props.apiKey
        ? { ws_url: props.endpoint, api_key: props.apiKey } : undefined);
      const value = response.ok && (await response.json())?.result;
      if (!controller.signal.aborted && typeof value === 'string' &&
          Object.prototype.hasOwnProperty.call(messages, value)) code = value as Result;
    } catch {
      // Neither cloud error bodies nor local fetch errors are safe for display.
    } finally {
      window.clearTimeout(timeout);
      if (mounted && probe === controller && generation === configGeneration()) {
        probe = undefined;
        setTesting(false);
        setResult(code);
      }
    }
  };

  // Refresh the read-only snapshot without overwriting any edits in the form.
  createEffect(() => { setSnapshot(props.saved); setFailed(false); });
  const refresh = async () => {
    if (refreshing()) return;
    const base = props.saved;
    setRefreshing(true);
    try {
      const next = await fetchQwenSettings();
      if (!mounted || generation !== configGeneration() || base !== props.saved) return;
      setSnapshot(next);
      setFailed(false);
    } catch {
      if (mounted && base === props.saved) setFailed(true);
    } finally {
      if (mounted) setRefreshing(false);
    }
  };
  const describe = (voice?: string, vad?: string, seconds?: number, custom?: string, city?: string) => {
    if (!voice || !['Momo', 'Cici', 'Tina'].includes(voice) ||
        !['server_vad', 'semantic_vad'].includes(vad ?? '') || !idleChoices.includes(seconds ?? 0)) return '—';
    return [custom ? custom + (zh() ? '（语气 ' : ' (style ') + voice + (zh() ? '）' : ')') : voice,
      t(vad === 'server_vad' ? 'qwenServer' : 'qwenSemantic'),
      seconds + (zh() ? ' 秒' : ' s'), city || (zh() ? '按 IP 定位' : 'IP location')].join(' · ');
  };
  return (
    <>
      <Show when={props.endpoint && props.endpoint !== props.entered}>
        <p class="qc-note">{zh() ? '补全地址' : 'Completed endpoint'} · <code>{props.endpoint}</code></p>
      </Show>
      <div class="qc-row qc-probe">
        <Button class="qc-tool" disabled={!canTest() || testing()} onClick={() => void test()}>
          {testing() ? (zh() ? '正在测试…' : 'Testing…') : (zh() ? '测试连接' : 'Test connection')}
        </Button>
        <span class="qc-note" role="status">{result() ? messages[result()!][zh() ? 0 : 1] : ''}</span>
      </div>
      {props.children}
      <TextArea label={zh() ? '百炼复刻音色 ID（可选）' : 'Model Studio voice ID (optional)'}
        rows={2} style={{ 'min-height': 'auto' }} autocomplete="off" autocapitalize="none"
        value={props.customVoice} onInput={(event) => props.onVoiceId(event.currentTarget.value)}
        hint={zh() ? '请填写当前北京业务空间为 qwen3.8-omni-flash-realtime 复刻的 voice_id。所选内置音色决定语气，留空恢复内置声音。保存后下次唤醒生效。'
          : 'Use a voice_id cloned for qwen3.8-omni-flash-realtime in this Beijing workspace. The built-in voice sets the style. Leave blank to restore its sound. Changes apply on the next wake after saving.'}
        error={!validCustomVoice(props.customVoice) && (zh()
          ? '请输入 8–256 个英文字母、数字、短横线或下划线，以字母开头，以字母或数字结尾。'
          : 'Use 8–256 letters (A-Z, a-z), digits, hyphens or underscores. Start with a letter and end with a letter or digit.')} />
      <Button class="qc-tool" size="xs" disabled={!props.customVoice} onClick={() => props.onVoiceId('')}>
        {zh() ? '清空复刻音色 ID' : 'Clear voice ID'}
      </Button>
      <TextArea label={zh() ? '默认天气城市（可选，留空自动按 IP 定位）' : 'Default weather city (optional, blank for IP location)'}
        rows={1} style={{ 'min-height': 'auto' }} autocomplete="off"
        value={props.defaultCity} onInput={(event) => props.onCity(event.currentTarget.value)}
        hint={zh() ? '天气由 Open-Meteo 提供。未指定城市时使用此设置，留空时按公网 IP 估算位置。保存后下次唤醒生效。'
          : 'Weather by Open-Meteo. If you ask without naming a city, a blank setting uses your public IP to estimate your location. Changes apply on the next wake.'}
        error={!validDefaultCity(props.defaultCity) && (zh()
          ? '城市名最多 63 个 UTF-8 字节，不能包含控制字符或网址。'
          : 'Use up to 63 UTF-8 bytes. Do not include control characters or URLs.')} />
      <SelectInput label={zh() ? '普通回答后待机时长' : 'Standby after a reply'}
        value={String(props.idle)} onChange={(event) => {
          const value = event.currentTarget.value;
          props.onIdle(idleChoices.find((seconds) => String(seconds) === value) ?? 0);
        }}>
        {idleChoices.map((seconds) => <option value={seconds}>{seconds}{zh() ? ' 秒' : ' seconds'}</option>)}
      </SelectInput>
      <div class="qc-note qc-runtime" style={{ "overflow-wrap": "anywhere" }} aria-live="polite">
        <div class="qc-row">
          <strong>{zh() ? '本次运行' : 'Running now'}</strong>
          <Button size="xs" class="qc-tool" disabled={refreshing()} onClick={() => void refresh()}>
            {zh() ? '刷新运行值' : 'Refresh runtime'}
          </Button>
        </div>
        <p>{snapshot().running_voice === '' ? (zh() ? '语音服务未运行' : 'Voice service is inactive')
          : describe(snapshot().running_voice, snapshot().running_vad_mode, snapshot().running_idle_seconds, snapshot().running_custom_voice, snapshot().running_default_city)}</p>
        <Show when={snapshot().wake_pending && snapshot().running_voice}>
          <p>{zh() ? '已保存 · 下次唤醒' : 'Saved · Next wake'} · {describe(snapshot().voice,
            snapshot().vad_mode, savedIdle(snapshot().idle_seconds), snapshot().custom_voice, snapshot().default_city)}</p>
        </Show>
        <Show when={snapshot().persona_pending && snapshot().running_voice}>
          <p>{zh() ? '已保存人设，下次唤醒生效。' : 'Saved persona applies on the next wake.'}</p>
        </Show>
        <Show when={snapshot().restart_required}>
          <p class="qc-warning">{zh() ? '部分设置待重启生效。' : 'Some saved changes require a restart.'}</p>
        </Show>
        <Show when={failed()}><p>{zh() ? '未能刷新，请重试。' : 'Refresh failed. Try again.'}</p></Show>
      </div>
    </>
  );
};
