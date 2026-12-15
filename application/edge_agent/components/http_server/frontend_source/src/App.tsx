import { createEffect, createMemo, createSignal, lazy, Match, on, onCleanup, onMount, Show, Suspense, Switch } from 'solid-js';
import type { Component } from 'solid-js';

import { fetchStatus, restartDevice } from './api/client';
import { Layout } from './components/layout/Layout';
import { LEAF_IDS } from './components/layout/Sidebar';
import { RestartOverlay, type RestartOverlayState } from './components/system/RestartOverlay';
import { ConnectionOverlay } from './components/system/ConnectionOverlay';
import { Button } from './components/ui/Button';
import { Banner } from './components/ui/Banner';
import { ToastViewport } from './components/ui/ToastViewport';
import { t } from './i18n';
import { anyDirty, type TabId } from './state/dirty';
import {
  appStatus,
  configGeneration,
  configSyncError,
  deviceConnected,
  invalidateConfig,
  reloadCapabilities,
  reloadLuaModules,
  reloadStatus,
} from './state/config';
import { pushToast } from './state/toast';

const StatusPage = lazy(() =>
  import('./pages/StatusPage').then((mod) => ({ default: mod.StatusPage })),
);
const BasicPage = lazy(() =>
  import('./pages/BasicPage').then((mod) => ({ default: mod.BasicPage })),
);
const WebReqPage = lazy(() =>
  import('./pages/WebReqPage').then((mod) => ({ default: mod.WebReqPage })),
);
const MemoryPage = lazy(() =>
  import('./pages/MemoryPage').then((mod) => ({ default: mod.MemoryPage })),
);
const LlmPage = lazy(() => import('./pages/LlmPage').then((mod) => ({ default: mod.LlmPage })));
const QwenPage = lazy(() => import('./pages/QwenPage').then((mod) => ({ default: mod.QwenPage })));
const ImPage = lazy(() => import('./pages/ImPage').then((mod) => ({ default: mod.ImPage })));
const CapabilitiesPage = lazy(() =>
  import('./pages/CapabilitiesPage').then((mod) => ({ default: mod.CapabilitiesPage })),
);
const SkillsPage = lazy(() =>
  import('./pages/SkillsPage').then((mod) => ({ default: mod.SkillsPage })),
);
const FilesPage = lazy(() =>
  import('./pages/FilesPage').then((mod) => ({ default: mod.FilesPage })),
);
const WebImPage = lazy(() =>
  import('./pages/WebImPage').then((mod) => ({ default: mod.WebImPage })),
);
const SetupWizardPage = lazy(() =>
  import('./pages/SetupWizardPage').then((mod) => ({ default: mod.SetupWizardPage })),
);

type RouteId = TabId | 'start';
type RestartRequestOptions = {
  targetTab?: TabId;
  reloadOnSuccess?: boolean;
  wifiChange?: boolean;
};

function readTabFromHash(): RouteId {
  const hash = window.location.hash.replace(/^#\/?/, '');
  if (hash === 'search') return 'webreq';
  if (hash === 'start') return 'start';
  return LEAF_IDS.includes(hash as TabId) ? (hash as TabId) : 'status';
}

const App: Component = () => {
  const dedicatedQwen = () => window.location.protocol === 'https:' && !!appStatus()?.qwen_state;
  const statusReady = createMemo(() => appStatus() !== null);
  const [currentTab, setCurrentTab] = createSignal<RouteId>(readTabFromHash());
  const [restartOverlay, setRestartOverlay] = createSignal<RestartOverlayState>({
    open: false,
    phase: 'requesting',
    error: null,
  });
  let restartTimer: ReturnType<typeof setTimeout> | null = null;
  let pollController: AbortController | null = null;
  let restartStartedAt = 0;
  let restartTarget: TabId | null = null;
  let restartReloadOnSuccess = false;
  let restartActive = false;
  let wifiRestartBoot: string | undefined;

  const clearRestartFlow = () => {
    restartActive = false;
    wifiRestartBoot = undefined;
    if (restartTimer) {
      clearTimeout(restartTimer);
      restartTimer = null;
    }
    pollController?.abort();
    pollController = null;
    restartReloadOnSuccess = false;
  };

  const closeRestartOverlay = () => {
    clearRestartFlow();
    setRestartOverlay({ open: false, phase: 'requesting', error: null });
  };

  const onHashChange = () => {
    if (dedicatedQwen()) {
      window.location.hash = '#qwen';
      return;
    }
    const next = readTabFromHash();
    if (next === currentTab()) return;
    if (anyDirty()) {
      const ok = window.confirm(t('unsavedConfirmLeave') as string);
      if (!ok) {
        window.location.hash = '#' + currentTab();
        return;
      }
    }
    setCurrentTab(next);
  };

  onMount(() => {
    window.addEventListener('hashchange', onHashChange);
    const poll = () => {
      if (!document.hidden) void reloadStatus().catch(() => undefined);
    };
    poll();
    const timer = window.setInterval(poll, 5000);
    document.addEventListener('visibilitychange', poll);
    onCleanup(() => {
      window.clearInterval(timer);
      document.removeEventListener('visibilitychange', poll);
    });
  });

  onCleanup(() => {
    clearRestartFlow();
    window.removeEventListener('hashchange', onHashChange);
  });

  createEffect(() => {
    window.location.hash = '#' + currentTab();
  });

  createEffect(() => {
    const status = appStatus();
    if (dedicatedQwen()) setCurrentTab('qwen');
    else if (status && currentTab() === 'qwen' && !status.qwen_state) setCurrentTab('status');
  });

  const handleSelectTab = (next: TabId) => {
    setCurrentTab(next);
  };

  createEffect(on([configGeneration, statusReady], () => {
    if (statusReady() && !dedicatedQwen()) void bootstrap();
  }));

  const bootstrap = async () => {
    const tasks: Array<[string, () => Promise<unknown>]> = [
      ['capabilities', () => reloadCapabilities()],
      ['luaModules', () => reloadLuaModules()],
    ];
    for (const [label, task] of tasks) {
      try {
        await task();
      } catch (err) {
        const message = (err as Error).message || 'Failed to initialise: ' + label;
        pushToast(message, 'error', 4500);
      }
    }
  };

  const scheduleNextPoll = () => {
    if (!restartActive) return;
    const deadlineAt = restartStartedAt + 30000;
    if (Date.now() >= deadlineAt) {
      setRestartOverlay({
        open: true,
        phase: 'error',
        error: t(wifiRestartBoot ? 'qwenReconnect' : 'restartOverlayTimeout') as string,
        deadlineAt,
      });
      return;
    }

    restartTimer = setTimeout(async () => {
      if (!restartActive) return;
      pollController?.abort();
      pollController = new AbortController();
      try {
        const status = await fetchStatus(
          wifiRestartBoot ? AbortSignal.timeout(4000) : pollController.signal,
        );
        if (!restartActive) return;
        if (wifiRestartBoot && status.boot_id === wifiRestartBoot) {
          scheduleNextPoll();
          return;
        }
        if (restartReloadOnSuccess) {
          window.location.reload();
          return;
        }
        await reloadStatus();
        closeRestartOverlay();
        if (restartTarget) {
          setCurrentTab(restartTarget);
        }
      } catch (err) {
        if (!restartActive) return;
        if ((err as Error).name !== 'AbortError') {
          setRestartOverlay({
            open: true,
            phase: 'polling',
            error: null,
            deadlineAt,
          });
        }
        scheduleNextPoll();
      }
    }, 2000);
  };

  const handleRestartRequest = async (options?: RestartRequestOptions) => {
    clearRestartFlow();
    restartActive = true;
    if (options?.wifiChange) wifiRestartBoot = appStatus()?.boot_id;
    restartTarget = options?.targetTab ?? null;
    restartReloadOnSuccess = options?.reloadOnSuccess ?? false;
    restartStartedAt = Date.now();
    const deadlineAt = restartStartedAt + 30000;
    setRestartOverlay({
      open: true,
      phase: 'requesting',
      error: null,
      deadlineAt,
    });

    try {
      const reply = await restartDevice();
      if (wifiRestartBoot && reply.ok !== true) throw new Error(t('qwenReconnect'));
      setRestartOverlay({
        open: true,
        phase: 'cooldown',
        error: null,
        deadlineAt,
      });
      restartTimer = setTimeout(() => {
        setRestartOverlay({
          open: true,
          phase: 'polling',
          error: null,
          deadlineAt,
        });
        scheduleNextPoll();
      }, 5000);
    } catch (err) {
      setRestartOverlay({
        open: true,
        phase: 'error',
        error: wifiRestartBoot ? t('qwenReconnect') : (err as Error).message,
        deadlineAt,
      });
    }
  };

  return (
    <>
      <Show when={deviceConnected() && configSyncError()}>
        <Banner kind="error" class="m-4">
          {t('configSyncFailed')}
          <Button
            class="ml-3"
            onClick={() =>
              void reloadStatus()
                .then(() => invalidateConfig())
                .catch(() => undefined)
            }
          >
            {t('configReload')}
          </Button>
        </Banner>
      </Show>
      <Show when={appStatus()}>
        <Show when={configGeneration() + 1} keyed>
          {(_generation) => (
            <fieldset
              class="min-w-0 border-0 m-0 p-0"
              disabled={!deviceConnected() || configSyncError()}
            >
              <Switch
                fallback={
                  <Layout currentTab={currentTab() as TabId} onSelectTab={handleSelectTab}>
                    <Suspense
                      fallback={
                        <div class="p-6 text-[var(--color-text-muted)]">{t('statusLoading')}</div>
                      }
                    >
                      <Show when={currentTab() === 'status'}>
                        <StatusPage onRestartRequest={() => void handleRestartRequest()} />
                      </Show>
                      <Show when={currentTab() === 'basic'}>
                        <BasicPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'llm'}>
                        <LlmPage />
                      </Show>
                      <Show when={currentTab() === 'qwen' && appStatus()?.qwen_state}>
                        <QwenPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'im'}>
                        <ImPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'webreq'}>
                        <WebReqPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'memory'}>
                        <MemoryPage />
                      </Show>
                      <Show when={currentTab() === 'webim'}>
                        <WebImPage />
                      </Show>
                      <Show when={currentTab() === 'capabilities'}>
                        <CapabilitiesPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'skills'}>
                        <SkillsPage
                          onRestartRequest={() =>
                            void handleRestartRequest({ reloadOnSuccess: true })
                          }
                        />
                      </Show>
                      <Show when={currentTab() === 'files'}>
                        <FilesPage />
                      </Show>
                    </Suspense>
                  </Layout>
                }
              >
                <Match when={dedicatedQwen()}>
                  <main class="h-screen overflow-auto">
                    <div class="max-w-5xl mx-auto w-full p-4 sm:p-6">
                      <Suspense fallback={<div class="p-6">{t('statusLoading')}</div>}>
                        <QwenPage
                          onRestartRequest={(wifiChange) => void handleRestartRequest({ reloadOnSuccess: true, wifiChange })}
                        />
                      </Suspense>
                    </div>
                  </main>
                </Match>
                <Match when={currentTab() === 'start'}>
                  <Suspense
                    fallback={
                      <div class="p-6 text-[var(--color-text-muted)]">{t('statusLoading')}</div>
                    }
                  >
                    <SetupWizardPage
                      onRestartRequest={(targetTab) => void handleRestartRequest({ targetTab })}
                    />
                  </Suspense>
                </Match>
              </Switch>
            </fieldset>
          )}
        </Show>
      </Show>
      <Show when={!deviceConnected() && !restartOverlay().open}>
        <ConnectionOverlay />
      </Show>
      <RestartOverlay
        state={restartOverlay()}
        hint={restartOverlay().open && wifiRestartBoot ? t('qwenReconnect') : undefined}
        onClose={closeRestartOverlay}
      />
      <ToastViewport />
    </>
  );
};

export default App;
