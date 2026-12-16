import { createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import { fetchQwenSettings, type QwenDiagnostics } from '../api/client';
import { Banner } from '../components/ui/Banner';
import { Button } from '../components/ui/Button';
import { t } from '../i18n';
import { configGeneration } from '../state/config';

const primary = [
  ['stalls', 'qwenStalls', ''],
  ['worst_stall_ms', 'qwenWorstStall', ' ms'],
  ['stall_ms', 'qwenStallTime', ' ms'],
  ['vad_interrupts', 'qwenInterruptions', ''],
  ['dropped_frames', 'qwenDrops', ''],
] as const;
const secondary = [
  ['output_hz', 'qwenOutputRate', ' Hz'],
  ['connections', 'qwenConnections', ''],
  ['max_gap_ms', 'qwenMaxGap', ' ms'],
  ['overflows', 'qwenOverflows', ''],
] as const;
const timings = [
  ['wake_cue_ms', 'qwenCueTime'],
  ['max_reply_ms', 'qwenReplyTime'],
  ['max_buffer_ms', 'qwenBufferTime'],
  ['max_stop_ms', 'qwenStopTime'],
] as const;

// Numeric wire values from qr_diag.h. Never display raw device-provided text.
const wakeLabels = [
  'qwenWakeNone', 'qwenWakePending', 'qwenWakeReady', 'qwenWakeIdle', 'qwenWakeCommand', 'qwenWakeFailed',
] as const;
const issueLabels = [
  undefined, 'qwenIssueWifi', 'qwenIssueClock', 'qwenIssueDns', 'qwenIssueLink', 'qwenIssueKey',
  'qwenIssueLimit', 'qwenIssueSpeaker', 'qwenIssueTimeout', 'qwenIssueModel', 'qwenIssueSend',
  'qwenIssueReceive', 'qwenIssueLocal', 'qwenIssueEndpoint',
] as const;

function wakeSummary(d: QwenDiagnostics) {
  const { wake_state: state, last_issue: issue } = d;
  if (state === undefined && issue === undefined) {
    return d.output_hz ? null : <p>{t('qwenNoConversation')}</p>;
  }
  // Keep the original counters readable even if the extension is partial or newer.
  const knownIssue = typeof issue === 'number' && Number.isInteger(issue) && issue >= 0 && issue < issueLabels.length;
  const knownState = typeof state === 'number' && Number.isInteger(state) && state >= 0 && state < wakeLabels.length &&
    (state !== 0 || (!d.output_hz && !d.connections && !issue)) &&
    (state < 2 || state === 5 || (!!d.output_hz && !!d.connections));
  const label = (knownState && knownIssue ? wakeLabels[state] : undefined) ?? 'qwenWakeUnknown';
  const hint = knownIssue ? issueLabels[issue] : undefined;
  return (
    <div class="mb-3 space-y-1 break-words">
      <p class="font-semibold">{t(label)}</p>
      <Show when={hint}>
        {(key) => (
          <p>
            <span class="font-medium">{t(knownState && state >= 2 && state <= 4 ? 'qwenEarlierIssue' : 'qwenLastIssue')}</span>
            {' · '}{t(key())}
          </p>
        )}
      </Show>
    </div>
  );
}

function isCounter(value: unknown): value is number {
  return typeof value === 'number' && Number.isInteger(value) && value >= 0 && value <= 0xffffffff;
}

export function validDiagnostics(d?: QwenDiagnostics): d is QwenDiagnostics {
  return !!d && [0, 16000, 24000].includes(d.output_hz) &&
    [...primary, ...secondary].every(([key]) => isCounter(d[key]));
}

export const QwenConversation: Component<{ initial: QwenDiagnostics; saving: boolean }> = (props) => {
  const generation = configGeneration();
  const [stats, setStats] = createSignal(props.initial);
  const [loading, setLoading] = createSignal(false);
  const [failed, setFailed] = createSignal(false);
  // Older firmware omits these fields. Only a local cue can precede a ready connection.
  const observed = () => timings.filter(([key]) => {
    const d = stats();
    const ms = d[key];
    return isCounter(ms) && ms > 0 && (d.output_hz || key === 'wake_cue_ms');
  });
  let mounted = true;
  onCleanup(() => { mounted = false; });

  // Never apply the settings returned alongside a snapshot to the editable form.
  const refresh = async () => {
    if (loading() || props.saving) return;
    setLoading(true);
    setFailed(false);
    try {
      const { diagnostics } = await fetchQwenSettings();
      if (!mounted || generation !== configGeneration()) return;
      if (validDiagnostics(diagnostics)) setStats(diagnostics);
      else setFailed(true);
    } catch {
      if (mounted && generation === configGeneration()) setFailed(true);
    } finally {
      if (mounted) setLoading(false);
    }
  };

  return (
    <details class="mx-5 border-t border-[var(--color-border-strong)]">
      <summary class="cursor-pointer py-4 font-semibold">{t('qwenConversation')}</summary>
      <div class="space-y-3 pb-4 text-sm" aria-busy={loading()}>
        <div aria-live="polite">
          <Show when={stats().video_mode === 0 || stats().video_mode === 1}>
            <p class="mb-1 font-semibold text-[var(--color-text-secondary)]">
              {t(stats().video_mode === 1 ? 'qwenVideoMode' : 'qwenContinuousMode')}
            </p>
          </Show>
          {wakeSummary(stats())}
          <Show when={stats().output_hz}>
            <dl class="grid gap-3 grid-cols-2 sm:grid-cols-3">
              <For each={primary}>
                {([key, label, unit]) => (
                  <div class="min-w-0 break-words">
                    <dt class="text-xs text-[var(--color-text-secondary)]">{t(label)}</dt>
                    <dd class="font-semibold text-lg tabular-nums">{stats()[key]}{unit}</dd>
                  </div>
                )}
              </For>
              <Show when={isCounter(stats().local_interrupts)}>
                <div class="min-w-0 break-words">
                  <dt class="text-xs text-[var(--color-text-secondary)]">{t('qwenLocalInterruptions')}</dt>
                  <dd class="font-semibold text-lg tabular-nums">{stats().local_interrupts}</dd>
                </div>
              </Show>
            </dl>
            <dl class="mt-3 space-y-1 text-xs text-[var(--color-text-secondary)]">
              <For each={secondary}>
                {([key, label, unit]) => (
                  <div class="flex flex-wrap justify-between gap-x-3">
                    <dt>{t(label)}</dt>
                    <dd class="tabular-nums">{stats()[key]}{unit}</dd>
                  </div>
                )}
              </For>
            </dl>
          </Show>
          <Show when={observed().length > 0}>
            <dl class="mt-3 space-y-1 text-xs text-[var(--color-text-secondary)]">
              <For each={observed()}>
                {([key, label]) => (
                  <div class="flex flex-wrap justify-between gap-x-3">
                    <dt>{t(label)}</dt>
                    <dd class="tabular-nums">{stats()[key]} ms</dd>
                  </div>
                )}
              </For>
            </dl>
            <p class="mt-1 text-xs text-[var(--color-text-secondary)]">{t('qwenTimingHint')}</p>
          </Show>
          <Show when={failed()}><Banner kind="error" message={t('qwenStatsError')} /></Show>
        </div>
        <p class="text-xs text-[var(--color-text-secondary)]">{t('qwenStatsHint')}</p>
        <Button size="sm" disabled={props.saving || loading()} onClick={() => void refresh()}>
          {loading() ? t('statusLoading') : t('qwenStatsRefresh')}
        </Button>
      </div>
    </details>
  );
};
