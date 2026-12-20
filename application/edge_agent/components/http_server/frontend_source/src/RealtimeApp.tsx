import { createSignal, onMount, Show } from 'solid-js';
import './pages/QwenRealtime.css';
import { QwenVolume } from './pages/QwenVolume';
import type { HeapInfo } from './api/client';
import { Banner } from './components/ui/Banner';
import { t } from './i18n';
import { QwenPage } from './pages/QwenPage';
import { appStatus, configGeneration, deviceConnected } from './state/config';
import { useDeviceSession } from './state/deviceSession';

function validHeap(heap?: HeapInfo) {
  return !!heap && [heap.total, heap.free, heap.min_free, heap.largest].every(
    (n) => Number.isSafeInteger(n) && n >= 0 && n <= heap.total,
  ) && heap.total > 0 && heap.min_free <= heap.free && heap.largest <= heap.free;
}

const kib = (bytes: number) => (bytes / 1024).toFixed(1);

function HeapCard(props: { title: string; heap?: HeapInfo }) {
  return (
    <Show when={validHeap(props.heap) && props.heap}>
      {(heap) => (
        <section class="p-4 rounded-[var(--radius-md)] bg-[var(--color-bg-surface)] text-sm">
          <h3 class="font-semibold mb-2 flex justify-between">
            {props.title}
            <span>{((1 - heap().free / heap().total) * 100).toFixed(1)}%</span>
          </h3>
          <dl class="grid grid-cols-[auto_1fr] gap-2 text-[var(--color-text-secondary)]">
            <dt>{t('heapFreeTotal')}</dt>
            <dd class="text-right">{kib(heap().free)} / {kib(heap().total)} KiB</dd>
            <dt>{t('heapMinFree')}</dt>
            <dd class="text-right">{kib(heap().min_free)} KiB</dd>
            <dt>{t('heapLargest')}</dt>
            <dd class="text-right">{kib(heap().largest)} KiB</dd>
          </dl>
        </section>
      )}
    </Show>
  );
}

export default function RealtimeApp() {
  const { handleRestartRequest, SessionOverlays } = useDeviceSession();
  const [persona, setPersona] = createSignal(window.location.hash === '#persona');
  onMount(() => {
    if (window.location.protocol !== 'https:' || window.location.hash !== '#persona') window.location.hash = '#qwen';
  });
  const memory = () => appStatus()?.memory;
  return (
    <>
      <main class="max-w-[1180px] mx-auto w-full sm:p-4">
        <Show when={appStatus()}>
          <Show when={configGeneration() + 1} keyed>
            {(_generation) => (
              <fieldset class="min-w-0 border-0 m-0 p-0" disabled={!deviceConnected()}>
                <Show when={!appStatus()?.readonly_reason}
                  fallback={<Banner kind="error" message={t('qwenStorageReadonly')} />}>
                  <Show when={!persona() && window.location.protocol === 'https:' &&
                    appStatus()?.qwen_state && appStatus()?.qwen_https === true && deviceConnected()}>
                    <div class="q-console"><QwenVolume /></div>
                  </Show>
                  <QwenPage
                    onPersonaChange={setPersona}
                    onRestartRequest={(wifiChange) => void handleRestartRequest({ reloadOnSuccess: true, wifiChange })}
                  />
                </Show>
              </fieldset>
            )}
          </Show>
          <Show when={!persona() && (validHeap(memory()?.internal) || validHeap(memory()?.psram))}>
            <details class="mt-4 p-4 rounded-[var(--radius-lg)] bg-[var(--color-bg-card)]">
              <summary class="cursor-pointer font-semibold">{t('heapTitle')}</summary>
              <div class="mt-3 grid sm:grid-cols-2 gap-3">
                <HeapCard title={t('heapInternal')} heap={memory()?.internal} />
                <HeapCard title="PSRAM" heap={memory()?.psram} />
              </div>
            </details>
          </Show>
        </Show>
      </main>
      <SessionOverlays />
    </>
  );
}
