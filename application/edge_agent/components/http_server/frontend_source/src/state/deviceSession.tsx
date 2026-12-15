import { createSignal, onCleanup, onMount, Show } from 'solid-js';
import { fetchStatus, restartDevice } from '../api/client';
import { RestartOverlay, type RestartOverlayState } from '../components/system/RestartOverlay';
import { ConnectionOverlay } from '../components/system/ConnectionOverlay';
import { ToastViewport } from '../components/ui/ToastViewport';
import { t } from '../i18n';
import { appStatus, deviceConnected, reloadStatus } from './config';
import type { TabId } from './dirty';

type RestartRequestOptions = {
  targetTab?: TabId;
  reloadOnSuccess?: boolean;
  wifiChange?: boolean;
};

// Both portals use the same boot-ID checks, polling and restart lifecycle.
export function useDeviceSession(setCurrentTab?: (next: TabId) => void) {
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

  onMount(() => {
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
  onCleanup(clearRestartFlow);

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
          setCurrentTab?.(restartTarget);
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

  const SessionOverlays = () => (
    <>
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

  return { handleRestartRequest, SessionOverlays };
}
