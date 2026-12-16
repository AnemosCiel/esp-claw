import { createEffect, createMemo, createSignal, lazy, Match, on, onCleanup, onMount, Show, Suspense, Switch } from 'solid-js';
import type { Component } from 'solid-js';

import { useDeviceSession } from './state/deviceSession';
import { Layout } from './components/layout/Layout';
import { LEAF_IDS } from './components/layout/Sidebar';
import { Button } from './components/ui/Button';
import { Banner } from './components/ui/Banner';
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
function readTabFromHash(): RouteId {
  const hash = window.location.hash.replace(/^#\/?/, '');
  if (hash === 'search') return 'webreq';
  if (hash === 'persona') return 'qwen';
  if (hash === 'start') return 'start';
  return LEAF_IDS.includes(hash as TabId) ? (hash as TabId) : 'status';
}

const App: Component = () => {
  const dedicatedQwen = () => window.location.protocol === 'https:' && !!appStatus()?.qwen_state;
  const statusReady = createMemo(() => appStatus() !== null);
  const [currentTab, setCurrentTab] = createSignal<RouteId>(readTabFromHash());
  const { handleRestartRequest, SessionOverlays } = useDeviceSession(setCurrentTab);

  const onHashChange = () => {
    if (dedicatedQwen()) {
      // The secure Qwen form owns both subpages and their shared draft.
      if (window.location.hash !== '#persona') window.location.hash = '#qwen';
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
  });

  onCleanup(() => {
    window.removeEventListener('hashchange', onHashChange);
  });

  createEffect(() => {
    const tab = currentTab();
    if (tab === 'qwen' && window.location.protocol === 'https:' && window.location.hash === '#persona') return;
    window.location.hash = '#' + tab;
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
                    <div class="max-w-[1180px] mx-auto w-full sm:p-4">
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
      <SessionOverlays />
    </>
  );
};

export default App;
