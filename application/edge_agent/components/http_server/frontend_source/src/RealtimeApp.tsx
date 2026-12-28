import { createEffect, createSignal, Match, onCleanup, onMount, Show, Switch } from 'solid-js';
import './pages/QwenPage.css';
import './pages/QwenRealtime.css';
import { Banner } from './components/ui/Banner';
import { currentLocale, t } from './i18n';
import { RhodesSkillsView } from './pages/realtime/RhodesSkillsView';
import { RhodesTasksView } from './pages/realtime/RhodesTasksView';
import { RhodesVoiceView } from './pages/realtime/RhodesVoiceView';
import { RhodesWifiView } from './pages/realtime/RhodesWifiView';
import { appStatus, configGeneration, deviceConnected } from './state/config';
import { useDeviceSession } from './state/deviceSession';
import { confirmTabSwitch } from './state/dirty';

type ConsoleRoute = 'wifi' | 'tasks' | 'voice' | 'persona' | 'skills';

function parseRoute(hash: string): ConsoleRoute {
  switch (hash) {
    case '#tasks':
      return 'tasks';
    case '#voice':
    case '#qwen':
      return 'voice';
    case '#persona':
      return 'persona';
    case '#skills':
      return 'skills';
    case '#wifi':
    default:
      return 'wifi';
  }
}

export default function RealtimeApp() {
  const { handleRestartRequest, SessionOverlays } = useDeviceSession();
  const zh = () => currentLocale() === 'zh-cn';
  const [route, setRoute] = createSignal<ConsoleRoute>(parseRoute(window.location.hash));
  const [personaMeta, setPersonaMeta] = createSignal<{ revision: string; active: number }>();
  const [skillCount, setSkillCount] = createSignal<number | null>(null);

  const syncHash = () => {
    const target = parseRoute(window.location.hash);
    if (target !== route()) {
      if (!confirmTabSwitch()) {
        window.history.replaceState(window.history.state, '', '#' + route());
        return;
      }
      setRoute(target);
    }
    const canonical = '#' + target;
    if (window.location.hash !== canonical) {
      window.history.replaceState(window.history.state, '', canonical);
    }
  };

  onMount(() => {
    syncHash();
    window.addEventListener('hashchange', syncHash);
    onCleanup(() => window.removeEventListener('hashchange', syncHash));
  });

  createEffect(() => {
    const r = route();
    document.title =
      r === 'wifi'
        ? zh()
          ? 'S31 · 无线维护控制台'
          : 'S31 · Wi-Fi Console'
        : r === 'tasks'
          ? zh()
            ? 'S31 · 任务监控控制台'
            : 'S31 · Task Monitor'
          : r === 'skills'
            ? zh()
              ? 'S31 · 技能脚本工坊'
              : 'S31 · Lua Skill Studio'
            : r === 'persona'
              ? t('qwenPersonaTitle')
              : t('qwenConsole');
  });

  const isReadonly = () => !!appStatus()?.readonly_reason;
  const voiceBadge = () => {
    const st = appStatus()?.qwen_state;
    if (st === 'ready') return zh() ? '对话中' : 'Live';
    if (st === 'sleeping') return zh() ? '待机' : 'Idle';
    if (st === 'connecting') return zh() ? '连接中' : 'Link';
    if (st === 'error') return zh() ? '异常' : 'Err';
    return zh() ? '待配置' : 'Setup';
  };
  const ip = (value: string | undefined) => (value && value !== '0.0.0.0' ? value : '—');
  const voiceTabActive = () => route() === 'voice' || route() === 'persona';

  return (
    <div class="rh-shell">
      <Show when={appStatus() && !isReadonly()}>
        <nav class="rh-sidebar" aria-label="Console Views">
          <div class="rh-sb-brand">
            <svg width="32" height="32" viewBox="0 0 42 42" fill="none" aria-hidden="true">
              <polygon points="21,2 40,21 21,40 2,21" stroke="#E1B84B" stroke-width="1.8" fill="#171A21" />
              <polygon points="21,10 32,21 21,32 10,21" stroke="#65E6FD" stroke-width="1.3" fill="none" />
              <path d="M16 21 L21 15 L26 21 L21 27 Z" fill="#E1B84B" />
            </svg>
            <div>
              <strong>ESP-CLAW S31</strong>
              <span>RHODES TERMINAL</span>
            </div>
          </div>

          <div class="rh-sb-eyebrow">CONSOLE VIEWS</div>

          <div class="rh-sb-list">
            <a
              href="#wifi"
              class="rh-sb-item"
              classList={{ 'rh-sb-active': route() === 'wifi' }}
              aria-current={route() === 'wifi' ? 'page' : undefined}
            >
              <svg class="rh-sb-icon" width="20" height="20" viewBox="0 0 24 24" fill="none" aria-hidden="true">
                <path d="M5 12.5a10 10 0 0 1 14 0" stroke="currentColor" stroke-width="2" stroke-linecap="round" />
                <path d="M8.5 16a5.5 5.5 0 0 1 7 0" stroke="currentColor" stroke-width="2" stroke-linecap="round" />
                <circle cx="12" cy="19.5" r="1.6" fill="#65E6FD" />
              </svg>
              <div class="rh-sb-copy">
                <strong>{zh() ? '无线维护控制台' : 'Wi-Fi Console'}</strong>
                <span>{zh() ? '默认首页 · 配网 · 维护' : 'Home · Provision · Sys'}</span>
              </div>
              <span
                class="rh-sb-badge"
                classList={{
                  'rh-sb-badge-green': !!appStatus()?.wifi_connected,
                  'rh-sb-badge-warn': !appStatus()?.wifi_connected,
                }}
              >
                {appStatus()?.wifi_connected ? (zh() ? '在线' : 'ON') : zh() ? '离线' : 'OFF'}
              </span>
            </a>

            <a
              href="#tasks"
              class="rh-sb-item"
              classList={{ 'rh-sb-active': route() === 'tasks' }}
              aria-current={route() === 'tasks' ? 'page' : undefined}
            >
              <svg class="rh-sb-icon" width="20" height="20" viewBox="0 0 24 24" fill="none" aria-hidden="true">
                <rect x="4" y="4" width="6.5" height="6.5" stroke="currentColor" stroke-width="1.6" />
                <rect x="13.5" y="4" width="6.5" height="6.5" stroke="currentColor" stroke-width="1.6" />
                <rect x="4" y="13.5" width="6.5" height="6.5" stroke="currentColor" stroke-width="1.6" />
                <rect x="13.5" y="13.5" width="6.5" height="6.5" fill="#E1B84B" />
              </svg>
              <div class="rh-sb-copy">
                <strong>{zh() ? '任务监控控制台' : 'Task Monitor'}</strong>
                <span>{zh() ? '现场任务 · 内存 · 诊断' : 'Tasks · Heap · Diag'}</span>
              </div>
              <span class="rh-sb-badge rh-sb-badge-cyan">{zh() ? '3 运行' : '3 RUN'}</span>
            </a>

            <a
              href="#voice"
              class="rh-sb-item"
              classList={{ 'rh-sb-active': voiceTabActive() }}
              aria-current={voiceTabActive() ? 'page' : undefined}
            >
              <svg class="rh-sb-icon" width="20" height="20" viewBox="0 0 24 24" fill="none" aria-hidden="true">
                <rect x="9" y="3" width="6" height="11" rx="3" stroke="currentColor" stroke-width="1.8" />
                <path d="M5 11a7 7 0 0 0 14 0" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" />
                <line x1="12" y1="18" x2="12" y2="21" stroke="#65E6FD" stroke-width="1.8" />
              </svg>
              <div class="rh-sb-copy">
                <strong>{zh() ? '语音交互控制台' : 'Voice Console'}</strong>
                <span>{zh() ? '音量 · 音色 · 性格人设' : 'Volume · Voice · Character'}</span>
              </div>
              <span
                class="rh-sb-badge"
                classList={{
                  'rh-sb-badge-cyan': appStatus()?.qwen_state === 'sleeping' || appStatus()?.qwen_state === 'ready',
                  'rh-sb-badge-red': appStatus()?.qwen_state === 'error',
                }}
              >
                {voiceBadge()}
              </span>
            </a>

            <a
              href="#skills"
              class="rh-sb-item"
              classList={{ 'rh-sb-active': route() === 'skills' }}
              aria-current={route() === 'skills' ? 'page' : undefined}
            >
              <svg class="rh-sb-icon" width="20" height="20" viewBox="0 0 24 24" fill="none" aria-hidden="true">
                <polyline points="8 7 3 12 8 17" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" />
                <polyline points="16 7 21 12 16 17" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" />
                <line x1="14" y1="5" x2="10" y2="19" stroke="#E1B84B" stroke-width="1.8" stroke-linecap="round" />
              </svg>
              <div class="rh-sb-copy">
                <strong>{zh() ? '技能脚本工坊' : 'Skill Studio'}</strong>
                <span>{zh() ? '单文件 Lua · 试跑 · 热更新' : 'Lua @skill · Run · Hot'}</span>
              </div>
              <span class="rh-sb-badge rh-sb-badge-cyan">
                {skillCount() !== null ? `${skillCount()} AI` : 'LUA'}
              </span>
            </a>
          </div>

          <div class="rh-sb-foot" aria-hidden="true">
            <Show
              when={route() === 'persona' && personaMeta()}
              fallback={
                <>
                  <span class="rh-sb-foot-k">
                    {voiceTabActive() ? 'VOICE DEFAULTS // LOCKED' : 'DEVICE LINK // ' + (window.location.protocol === 'https:' ? 'HTTPS' : 'HTTP')}
                  </span>
                  <span>
                    {voiceTabActive() ? 'qwen3.8 · server_vad · 15s' : `IP: ${ip(appStatus()?.ip)}`}
                  </span>
                  <span class="rh-sb-foot-sub">
                    {voiceTabActive()
                      ? zh()
                        ? '唤醒词：Sophia'
                        : 'Wake: Sophia'
                      : `MODE: ${appStatus()?.wifi_mode?.toUpperCase() || '—'}`}
                  </span>
                </>
              }
            >
              {(meta) => (
                <>
                  <span class="rh-sb-foot-k rh-foot-gold">DATA ARCHIVE // REV #{meta().revision}</span>
                  <span>{zh() ? `活动档案：${meta().active ? '成员 ' + meta().active : '访客'}` : `Active slot: ${meta().active}`}</span>
                  <span class="rh-sb-foot-sub">{zh() ? '仅存板载 DATA 分区' : 'Local DATA only'}</span>
                </>
              )}
            </Show>
          </div>
        </nav>
      </Show>

      <main class="rh-main">
        <Show when={appStatus()}>
          <Show when={configGeneration() + 1} keyed>
            {(_generation) => (
              <fieldset class="min-w-0 border-0 m-0 p-0" disabled={!deviceConnected()}>
                <Show
                  when={!isReadonly()}
                  fallback={
                    <div class="rh-readonly-wrap">
                      <Banner kind="error" message={t('qwenStorageReadonly')} />
                    </div>
                  }
                >
                  <Switch>
                    <Match when={route() === 'wifi'}>
                      <RhodesWifiView
                        onRestartRequest={(wifiChange) =>
                          void handleRestartRequest({ reloadOnSuccess: true, wifiChange })
                        }
                      />
                    </Match>
                    <Match when={route() === 'tasks'}>
                      <RhodesTasksView
                        onRestartRequest={(wifiChange) =>
                          void handleRestartRequest({ reloadOnSuccess: true, wifiChange })
                        }
                      />
                    </Match>
                    <Match when={route() === 'voice' || route() === 'persona'}>
                      <RhodesVoiceView
                        persona={route() === 'persona'}
                        onPersonaMeta={setPersonaMeta}
                        onRestartRequest={(wifiChange) =>
                          void handleRestartRequest({ reloadOnSuccess: true, wifiChange })
                        }
                      />
                    </Match>
                    <Match when={route() === 'skills'}>
                      <RhodesSkillsView onCountChange={setSkillCount} />
                    </Match>
                  </Switch>
                </Show>
              </fieldset>
            )}
          </Show>
        </Show>
      </main>
      <SessionOverlays />
    </div>
  );
}
