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

export function validDiagnostics(d?: QwenDiagnostics): d is QwenDiagnostics {
  return !!d && [0, 16000, 24000].includes(d.output_hz) &&
    [...primary, ...secondary].every(([key]) =>
      Number.isInteger(d[key]) && d[key] >= 0 && d[key] <= 0xffffffff);
}

export const QwenConversation: Component<{ initial: QwenDiagnostics; saving: boolean }> = (props) => {
  const generation = configGeneration();
  const [stats, setStats] = createSignal(props.initial);
  const [loading, setLoading] = createSignal(false);
  const [failed, setFailed] = createSignal(false);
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
          <Show when={stats().output_hz} fallback={<p>{t('qwenNoConversation')}</p>}>
            <dl class="grid gap-3 grid-cols-2 sm:grid-cols-3">
              <For each={primary}>
                {([key, label, unit]) => (
                  <div class="min-w-0 break-words">
                    <dt class="text-xs text-[var(--color-text-secondary)]">{t(label)}</dt>
                    <dd class="font-semibold text-lg tabular-nums">{stats()[key]}{unit}</dd>
                  </div>
                )}
              </For>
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
