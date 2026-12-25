import { createSignal, onCleanup, onMount, type Component } from 'solid-js';
import { requestVolume, type VolumeState, type VolumeUpdate } from '../api/client';
import { Button } from '../components/ui/Button';
import { currentLocale } from '../i18n';
import { configGeneration, deviceConnected } from '../state/config';

const messages = {
  loading: ['正在读取音量…', 'Reading volume…'],
  applying: ['正在调整…', 'Adjusting…'],
  pending: ['已生效，等待保存。', 'Applied. Waiting for storage.'],
  unsaved: ['当前音量尚未确认保存。', 'Could not confirm whether the current volume is saved.'],
  saved: ['已生效并保存。', 'Applied and saved.'],
  changed: ['音量已变化，已显示设备当前值。', 'Volume changed. Showing device values.'],
  failed: ['无法确认音量，请重新读取。', 'Volume unknown. Refresh to check.'],
  verifyFailed: ['已生效，回读失败。请重新读取。', 'Applied. Refresh to verify storage.'],
};
type Status = keyof typeof messages;
const valid = (v: VolumeState) =>
  v &&
  Object.keys(v).length === 3 &&
  Number.isInteger(v.level) &&
  v.level >= 0 &&
  v.level <= 100 &&
  typeof v.muted === 'boolean' &&
  typeof v.saved === 'boolean';

export const QwenVolume: Component = () => {
  const generation = configGeneration();
  const zh = () => currentLocale() === 'zh-cn';
  const [value, setValue] = createSignal<VolumeUpdate>({});
  const [status, setStatus] = createSignal<Status>('loading');
  const [working, setWorking] = createSignal(false);
  const enabled = () => deviceConnected() && value().level !== undefined && status() !== 'failed';
  let queued: VolumeUpdate | undefined;
  let pending: AbortController | undefined;
  let timer: number | undefined;
  let disposed = false;
  const current = () => !disposed && generation === configGeneration() && deviceConnected();

  const takeQueued = () => {
    const update = queued;
    queued = undefined;
    return update;
  };
  const run = async (verify?: VolumeState, attempt = 0) => {
    if (!current() || pending) return;
    window.clearTimeout(timer);
    const update = takeQueued();
    const controller = new AbortController();
    pending = controller;
    const timeout = window.setTimeout(() => controller.abort(), 6000);
    setWorking(true);
    if (!update && !verify) setStatus('loading');
    try {
      const response = await requestVolume(controller.signal, update);
      if (!response.ok) throw new Error();
      const next: VolumeState = await response.json();
      if (
        !valid(next) ||
        controller.signal.aborted ||
        (update?.level !== undefined && next.level !== update.level) ||
        (update?.muted !== undefined && next.muted !== update.muted)
      ) {
        throw new Error();
      }
      if (!current()) return;
      setValue({ level: next.level, muted: next.muted, ...queued });
      if (queued) return;
      const changed = verify && (next.level !== verify.level || next.muted !== verify.muted);
      if (changed) setStatus('changed');
      else if (next.saved && !update) setStatus('saved');
      else if ((!update && !verify) || attempt >= 3) setStatus('unsaved');
      else {
        setStatus('pending');
        timer = window.setTimeout(() => void run(next, attempt + 1), 650 * (attempt + 1));
      }
    } catch {
      if (current() && (update || !queued)) {
        queued = undefined;
        setStatus(verify ? 'verifyFailed' : 'failed');
        if (!verify) setValue({});
      }
    } finally {
      window.clearTimeout(timeout);
      pending = undefined;
      setWorking(false);
      if (queued && current()) void run();
    }
  };

  const change = (patch: VolumeUpdate) => {
    if (!enabled()) return;
    window.clearTimeout(timer);
    queued = { ...queued, ...patch };
    setValue({ ...value(), ...patch });
    setStatus('applying');
    if (!pending) {
      if (patch.muted !== undefined) void run();
      else timer = window.setTimeout(() => void run(), 90);
    }
  };
  onMount(() => void run());
  onCleanup(() => {
    disposed = true;
    window.clearTimeout(timer);
    pending?.abort();
  });

  const pct = () => `${value().level ?? 0}%`;

  return (
    <section
      class="qc-panel qc-volume rh-card-gold rh-volume-panel"
      aria-labelledby="volume-title"
      style={{ '--vol-pct': pct() }}
    >
      <div class="qc-row rh-vol-head">
        <div>
          <h2 id="volume-title">
            <span>02 //</span> {zh() ? '播放音量与静音' : 'Playback volume'}
          </h2>
          <p class="rh-vol-sub">
            {zh() ? '末级软限幅 DRC · 静音 16ms 渐弱排空' : 'Soft-limiter DRC · 16ms fade mute'}
          </p>
        </div>
        <strong class="rh-vol-num">{value().level === undefined ? '—' : value().level + '%'}</strong>
      </div>
      <input
        type="range"
        min="0"
        max="100"
        step="1"
        aria-labelledby="volume-title"
        aria-describedby="volume-status"
        disabled={!enabled()}
        value={value().level ?? 0}
        onInput={(event) => change({ level: event.currentTarget.valueAsNumber })}
      />
      <div class="qc-row rh-vol-actions">
        <Button
          class="qc-tool"
          disabled={!enabled()}
          aria-label={zh() ? '静音' : 'Mute'}
          aria-pressed={value().muted}
          onClick={() => change({ muted: !value().muted })}
        >
          {zh() ? '静音' : 'Mute'} ·{' '}
          {value().muted === undefined ? '—' : value().muted ? (zh() ? '开' : 'On') : zh() ? '关' : 'Off'}
        </Button>
        <Button class="qc-tool" disabled={working() || status() === 'applying'} onClick={() => void run()}>
          {zh() ? '重新读取' : 'Refresh'}
        </Button>
      </div>
      <p
        id="volume-status"
        role="status"
        class="qc-note"
        classList={{
          'qc-connected': status() === 'saved',
          'qc-warning': ['failed', 'verifyFailed', 'unsaved', 'changed'].includes(status()),
        }}
      >
        {messages[status()][zh() ? 0 : 1]}
      </p>
    </section>
  );
};
