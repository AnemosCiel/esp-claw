import { createEffect, createSignal, onCleanup, onMount, Show, type Component } from 'solid-js';
import { fetchQwenSettings, type HeapInfo, type QwenDiagnostics } from '../../api/client';
import { Banner } from '../../components/ui/Banner';
import { Button } from '../../components/ui/Button';
import { currentLocale, t } from '../../i18n';
import { appStatus, configGeneration, deviceConnected } from '../../state/config';
import { validDiagnostics } from '../QwenConversation';

function validHeap(heap?: HeapInfo): heap is HeapInfo {
  return (
    !!heap &&
    [heap.total, heap.free, heap.min_free, heap.largest].every(
      (n) => Number.isSafeInteger(n) && n >= 0 && n <= heap.total,
    ) &&
    heap.total > 0 &&
    heap.min_free <= heap.free &&
    heap.largest <= heap.free
  );
}

const kib = (bytes: number) => (bytes / 1024).toFixed(1);
const mib = (bytes: number) => (bytes / (1024 * 1024)).toFixed(2);
const usedPct = (heap: HeapInfo) => ((1 - heap.free / heap.total) * 100);

const wakeLabels = [
  'qwenWakeNone',
  'qwenWakePending',
  'qwenWakeReady',
  'qwenWakeIdle',
  'qwenWakeCommand',
  'qwenWakeFailed',
] as const;

const issueLabels = [
  undefined,
  'qwenIssueWifi',
  'qwenIssueClock',
  'qwenIssueDns',
  'qwenIssueLink',
  'qwenIssueKey',
  'qwenIssueLimit',
  undefined,
  'qwenIssueTimeout',
  'qwenIssueModel',
  'qwenIssueSend',
  'qwenIssueReceive',
  'qwenIssueLocal',
  'qwenIssueEndpoint',
] as const;

export const RhodesTasksView: Component<{
  onRestartRequest: (wifiChange?: boolean) => void;
}> = (props) => {
  const zh = () => currentLocale() === 'zh-cn';
  const generation = configGeneration();
  const secure = window.location.protocol === 'https:';
  const available = () => secure && !!appStatus()?.qwen_state && appStatus()?.qwen_https === true;

  const [stats, setStats] = createSignal<QwenDiagnostics>();
  const [city, setCity] = createSignal('');
  const [voice, setVoice] = createSignal('Momo');
  const [loading, setLoading] = createSignal(false);
  const [failed, setFailed] = createSignal(false);
  const [history, setHistory] = createSignal<number[]>([]);
  const [clock, setClock] = createSignal(new Date());

  let mounted = true;
  onCleanup(() => {
    mounted = false;
  });

  const refreshDiagnostics = async () => {
    if (!available() || loading()) return;
    setLoading(true);
    setFailed(false);
    try {
      const reply = await fetchQwenSettings();
      if (!mounted || generation !== configGeneration()) return;
      if (reply.running_voice || reply.voice) setVoice(reply.running_voice || reply.voice);
      setCity(reply.running_default_city ?? reply.default_city ?? '');
      if (validDiagnostics(reply.diagnostics)) {
        setStats(reply.diagnostics);
      } else if (reply.diagnostics !== undefined) {
        setFailed(true);
      }
    } catch {
      if (mounted && generation === configGeneration()) setFailed(true);
    } finally {
      if (mounted) setLoading(false);
    }
  };

  onMount(() => {
    void refreshDiagnostics();
    const timer = window.setInterval(() => setClock(new Date()), 1000);
    onCleanup(() => window.clearInterval(timer));
  });

  const internal = () => {
    const h = appStatus()?.memory?.internal;
    return validHeap(h) ? h : undefined;
  };
  const psram = () => {
    const h = appStatus()?.memory?.psram;
    return validHeap(h) ? h : undefined;
  };

  // Track rolling PSRAM occupancy samples for the tactical trend sparkline.
  createEffect(() => {
    const p = psram();
    if (!p) return;
    const pct = Math.min(100, Math.max(0, usedPct(p)));
    setHistory((prev) => {
      const base = prev.length ? prev : [pct, pct, pct, pct, pct, pct];
      return [...base.slice(-11), pct];
    });
  });

  const sparklinePoints = () => {
    const pts = history();
    if (pts.length < 2) return '12,86 348,86';
    return pts
      .map((val, i) => {
        const x = 12 + (i / (pts.length - 1)) * 336;
        const y = 104 - (Math.min(100, Math.max(0, val)) / 100) * 90;
        return `${x.toFixed(1)},${y.toFixed(1)}`;
      })
      .join(' ');
  };

  const wakeText = () => {
    const d = stats();
    if (!d) return zh() ? '等待读取最近对话诊断' : 'Waiting for diagnostics';
    const st = d.wake_state;
    const iss = d.last_issue;
    if (st === undefined && iss === undefined) {
      return d.output_hz ? (zh() ? '最近对话正常完成' : 'Last conversation completed') : t('qwenNoConversation');
    }
    const knownIssue = typeof iss === 'number' && Number.isInteger(iss) && iss >= 0 && iss < issueLabels.length;
    const knownState =
      typeof st === 'number' &&
      Number.isInteger(st) &&
      st >= 0 &&
      st < wakeLabels.length &&
      (st !== 0 || (!d.output_hz && !d.connections && !iss)) &&
      (st < 2 || st === 5 || (!!d.output_hz && !!d.connections));
    const base = t((knownState && knownIssue ? wakeLabels[st] : undefined) ?? 'qwenWakeUnknown');
    const hint = knownIssue && issueLabels[iss] ? t(issueLabels[iss]!) : '';
    return hint ? `${base} · ${hint}` : base;
  };

  const timeStr = () => {
    const d = clock();
    return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}:${String(d.getSeconds()).padStart(2, '0')}`;
  };

  const voiceState = () => appStatus()?.qwen_state ?? 'standby';

  return (
    <section class="rh-view rh-tasks-view">
      <header class="qc-hud rh-hud">
        <div class="rh-hud-left">
          <h1>
            ESP-CLAW S31 <span>//</span> {zh() ? '任务执行监控控制台' : 'TASK MONITOR CONSOLE'}
          </h1>
        </div>
        <div class="rh-hud-right">
          <span class="rh-clock-pill">
            {zh() ? '终端时钟' : 'CLOCK'} {timeStr()}
          </span>
          <span
            class="qc-protocol rh-protocol-pill"
            classList={{ 'qc-connected': deviceConnected() && available() }}
          >
            {secure ? 'HTTPS' : 'HTTP'} · {deviceConnected() ? t('qwenDeviceOnline') : t('qwenDeviceOffline')}
          </span>
        </div>
      </header>

      <div class="rh-tasks-content">
        {/* Top 3-Column Telemetry Band */}
        <div class="rh-telemetry-band">
          {/* 01 // Device Status + DIRAM */}
          <section class="rh-band-card">
            <span class="rh-mono-eyebrow">01 // {zh() ? '设备状态与内部 RAM' : 'DEVICE & DIRAM'}</span>
            <div class="rh-hero-state">
              <span
                class="rh-hero-bar"
                classList={{ 'rh-bar-err': voiceState() === 'error', 'rh-bar-gold': voiceState() === 'unconfigured' }}
              />
              <div class="rh-hero-copy">
                <strong class="rh-hero-title" classList={{ 'qc-warning': voiceState() === 'error' }}>
                  {voiceState() === 'error'
                    ? zh()
                      ? '存在异常'
                      : 'Fault'
                    : zh()
                      ? '运行中'
                      : 'Running'}
                </strong>
                <span class="rh-hero-sub">
                  {zh() ? '3 项内置任务托管中 · 1 项阶段二预留' : '3 built-in tasks active · 1 reserved'}
                </span>
              </div>
            </div>

            <Show
              when={internal()}
              fallback={<p class="qc-note">{zh() ? '设备未上报内部 RAM 统计。' : 'DIRAM telemetry unavailable.'}</p>}
            >
              {(heap) => {
                const pct = () => usedPct(heap()).toFixed(1);
                return (
                  <div class="rh-diram-box">
                    <div class="rh-heap-head">
                      <span>{t('heapInternal')}</span>
                      <span class="rh-heap-pct">{pct()}%</span>
                    </div>
                    <div class="rh-heap-track">
                      <div class="rh-heap-fill" style={{ width: `${pct()}%` }} />
                    </div>
                    <dl class="rh-heap-dl">
                      <dt>{t('heapFreeTotal')}</dt>
                      <dd>
                        {kib(heap().free)} / {kib(heap().total)} KiB
                      </dd>
                      <dt>{t('heapMinFree')}</dt>
                      <dd>{kib(heap().min_free)} KiB</dd>
                      <dt>{t('heapLargest')}</dt>
                      <dd>{kib(heap().largest)} KiB</dd>
                    </dl>
                  </div>
                );
              }}
            </Show>
          </section>

          {/* 02 // PSRAM Memory Trend Chart */}
          <section class="rh-band-card">
            <span class="rh-mono-eyebrow">02 // {zh() ? '外部 PSRAM 内存监控' : 'EXTERNAL PSRAM MONITOR'}</span>
            <Show
              when={psram()}
              fallback={<p class="qc-note">{zh() ? '设备未上报 PSRAM 统计。' : 'PSRAM telemetry unavailable.'}</p>}
            >
              {(heap) => {
                const pct = () => usedPct(heap()).toFixed(1);
                return (
                  <>
                    <div class="rh-psram-head">
                      <strong class="rh-psram-pct">{pct()}%</strong>
                      <div class="rh-psram-meta">
                        <span>
                          {zh() ? '可用' : 'Free'} {mib(heap().free)} / {mib(heap().total)} MiB
                        </span>
                        <span>
                          {t('heapMinFree')}: {mib(heap().min_free)} MiB · {t('heapLargest')}: {mib(heap().largest)} MiB
                        </span>
                      </div>
                    </div>
                    <svg class="rh-sparkline" viewBox="0 0 360 114" fill="none" aria-hidden="true">
                      <rect width="360" height="114" fill="#0D0F14" stroke="#242B37" stroke-width="1" />
                      <line
                        x1="8"
                        y1="24"
                        x2="352"
                        y2="24"
                        stroke="#FF5252"
                        stroke-opacity="0.65"
                        stroke-width="1"
                        stroke-dasharray="4 4"
                      />
                      <line x1="8" y1="60" x2="352" y2="60" stroke="#232936" stroke-width="1" />
                      <line x1="8" y1="92" x2="352" y2="92" stroke="#232936" stroke-width="1" />
                      <polyline points={sparklinePoints()} stroke="#65E6FD" stroke-width="2.2" fill="none" />
                    </svg>
                    <p class="rh-sparkline-note">
                      {zh() ? '实时占用趋势（红虚线 = 85% 警戒线）' : 'Live usage trend (dashed red = 85% alert)'}
                    </p>
                  </>
                );
              }}
            </Show>
          </section>

          {/* 03 // Recent Conversation Diagnostics */}
          <section class="rh-band-card rh-diag-card">
            <div class="rh-panel-head">
              <span class="rh-mono-eyebrow">03 // {zh() ? '最近对话诊断' : 'LAST CONVERSATION'}</span>
              <span
                class="rh-state-badge"
                classList={{
                  'rh-state-good': !stats()?.last_issue,
                  'rh-state-warn': !!stats()?.last_issue,
                }}
              >
                {stats()?.last_issue ? (zh() ? '存在历史异常' : 'Issue noted') : zh() ? '0 项异常' : 'Nominal'}
              </span>
            </div>

            <div class="rh-diag-tiles">
              <div class="rh-diag-tile rh-dt-green">
                <span>{zh() ? '首响耗时' : 'First reply'}</span>
                <strong>{stats()?.max_reply_ms ? `${stats()!.max_reply_ms} ms` : '—'}</strong>
              </div>
              <div class="rh-diag-tile rh-dt-cyan">
                <span>{t('qwenOutputRate')}</span>
                <strong>{stats()?.output_hz ? `${stats()!.output_hz} Hz` : '—'}</strong>
              </div>
              <div class="rh-diag-tile rh-dt-silver">
                <span>{zh() ? '播放停顿 / 丢帧' : 'Stalls / Drops'}</span>
                <strong>
                  {stats() ? `${stats()!.stalls} / ${stats()!.dropped_frames}` : '—'}
                </strong>
              </div>
              <div class="rh-diag-tile rh-dt-gold">
                <span>{zh() ? '本地 / 云端打断' : 'Local / Cloud Int'}</span>
                <strong>
                  {stats()
                    ? `${stats()!.local_interrupts ?? 0} / ${stats()!.vad_interrupts}`
                    : '—'}
                </strong>
              </div>
            </div>

            <p class="qc-note rh-wake-summary" aria-live="polite">
              {wakeText()}
            </p>
            <Show when={failed()}>
              <Banner kind="error" message={t('qwenStatsError')} />
            </Show>

            <div class="rh-diag-actions">
              <Button
                class="qc-tool rh-btn-outline-gold"
                disabled={!available() || loading()}
                onClick={() => void refreshDiagnostics()}
              >
                {loading() ? t('statusLoading') : `↻ ${t('qwenStatsRefresh')}`}
              </Button>
              <Button class="qc-tool rh-btn-danger" onClick={() => props.onRestartRequest(false)}>
                {t('sysInfoRestart')}
              </Button>
            </div>
          </section>
        </div>

        {/* Bottom TASKS // 04 Grid */}
        <div class="rh-tasks-sec-head">
          <span class="rh-brand-tag">TASKS // 04</span>
          <h2>{zh() ? '现场任务与内置技能' : 'Field Tasks & Built-in Skills'}</h2>
          <span class="rh-sec-note">
            {zh()
              ? '3 项内置任务随系统托管运行 · 1 项预留给阶段二 Lua 引擎自定义脚本'
              : '3 built-in tasks managed by firmware · 1 slot reserved for Phase 2 user Lua tasks'}
          </span>
        </div>

        <div class="rh-task-cards">
          {/* Task 01: Realtime Voice Engine */}
          <article class="rh-task-card rh-task-primary">
            <span class="rh-task-wm" aria-hidden="true">01</span>
            <span class="rh-task-pill rh-pill-green">
              {voiceState() === 'ready'
                ? zh()
                  ? '对话中'
                  : 'Active'
                : voiceState() === 'sleeping'
                  ? zh()
                    ? '运行中'
                    : 'Running'
                  : zh()
                    ? '待配置'
                    : 'Setup'}
            </span>
            <h3>{zh() ? '实时语音引擎' : 'Realtime Voice Engine'}</h3>
            <code class="rh-task-file">qwen_realtime.c</code>
            <p class="rh-task-desc">
              {zh()
                ? '独占 I2C0 / I2S0 / ES8311 与功放，本地 WakeNet 10 唤醒「Sophia」并连接百炼实时语音。'
                : 'Owns I2C0/I2S0/ES8311/PA, listens for WakeNet 10 “Sophia” and streams realtime voice.'}
            </p>
            <div class="rh-task-box">
              <span>{zh() ? '当前策略（默认锁定）' : 'Locked defaults'}</span>
              <strong>{voice()} · semantic_vad · 15s</strong>
              <small>qwen3.8-omni-flash-realtime</small>
            </div>
            <a class="rh-task-link" href="#voice">
              {zh() ? '前往语音交互控制台 ›' : 'Open Voice Console ›'}
            </a>
          </article>

          {/* Task 02: Local Weather Lua Skill */}
          <article class="rh-task-card">
            <span class="rh-task-wm" aria-hidden="true">02</span>
            <span class="rh-task-pill rh-pill-cyan">{zh() ? '就绪' : 'Ready'}</span>
            <h3>{zh() ? '当地天气技能' : 'Local Weather Skill'}</h3>
            <code class="rh-task-file">skill_local_weather.lua</code>
            <p class="rh-task-desc">
              {zh()
                ? '内置可信 Lua 技能，调用 Open-Meteo 实时天气与今明预报，未填城市时自动 IP 定位。'
                : 'Trusted Lua skill querying Open-Meteo forecast with automatic IP geolocation.'}
            </p>
            <div class="rh-task-box">
              <span>{zh() ? '当前位置策略' : 'Location policy'}</span>
              <strong>{city() || (zh() ? '自动按公网 IP 定位' : 'Auto IP Geolocation')}</strong>
              <small>Open-Meteo · {zh() ? '免 Key · 5 秒超时保护' : 'No key · 5s cap'}</small>
            </div>
            <a class="rh-task-link rh-task-link-muted" href="#voice">
              {zh() ? '在语音台调整默认城市 ›' : 'Edit default city ›'}
            </a>
          </article>

          {/* Task 03: Local LED Control Skill */}
          <article class="rh-task-card">
            <span class="rh-task-wm" aria-hidden="true">03</span>
            <span class="rh-task-pill rh-pill-cyan">{zh() ? '就绪' : 'Ready'}</span>
            <h3>{zh() ? '本地灯控技能' : 'Local LED Control'}</h3>
            <code class="rh-task-file">skill_led_control.lua</code>
            <p class="rh-task-desc">
              {zh()
                ? '板载 WS2812 状态灯与语音控灯指令，控灯成功后自动启用 8 秒快捷待机。'
                : 'Onboard WS2812 indicator & voice LED control with 8s quick standby.'}
            </p>
            <div class="rh-task-box">
              <span>{zh() ? '状态灯仲裁策略' : 'Indicator policy'}</span>
              <strong>{zh() ? '故障红最高优先 · 慢工具轻蓝' : 'Fault red top priority'}</strong>
              <small>{zh() ? '语音可说“把灯调成蓝色”' : 'Try “turn the light blue”'}</small>
            </div>
            <span class="rh-task-link rh-task-link-static">
              {zh() ? '随系统启动自动托管' : 'Managed automatically'}
            </span>
          </article>

          {/* Task 04: Phase 2 User Lua Task Slot */}
          <article class="rh-task-card rh-task-reserved">
            <span class="rh-task-wm" aria-hidden="true">04</span>
            <span class="rh-task-pill rh-pill-muted">{zh() ? '阶段二预留' : 'Phase 2'}</span>
            <h3>{zh() ? '用户 Lua 任务槽' : 'User Lua Task Slot'}</h3>
            <code class="rh-task-file">user_task.lua</code>
            <p class="rh-task-desc">
              {zh()
                ? '为第二阶段 Lua + C/C++ 底层 API 封装与用户自定义自动化任务预留的专属监控槽位。'
                : 'Reserved monitor slot for Phase 2 Lua + C/C++ APIs and scheduled user scripts.'}
            </p>
            <div class="rh-task-box">
              <span>{zh() ? '接入规划' : 'Roadmap'}</span>
              <strong>{zh() ? '支持启停、定时计划与 CLI 联动' : 'Start/stop, cron & CLI hooks'}</strong>
              <small>{zh() ? '当前只读占位，不占用额外堆内存' : 'Zero heap overhead while idle'}</small>
            </div>
            <span class="rh-task-link rh-task-link-static">
              {zh() ? '阶段二开放管理' : 'Available in Phase 2'}
            </span>
          </article>
        </div>
      </div>
    </section>
  );
};
