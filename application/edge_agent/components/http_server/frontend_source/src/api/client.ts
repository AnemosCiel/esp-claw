const TAR_BLOCK = 512;
const TAR_MAX_DEPTH = 3;
const TAR_MAX_FILES = 50;

type BlobBytes = Uint8Array<ArrayBuffer>;

export type AppConfig = {
  wifi_ssid: string;
  wifi_password: string;
  ap_ssid: string;
  ap_password: string;
  ap_behavior: string;
  llm_api_key: string;
  llm_backend_type: string;
  llm_endpoint_provider: string;
  llm_model: string;
  llm_base_url: string;
  llm_auth_type: string;
  llm_timeout_ms: string;
  llm_max_tokens: string;
  llm_default_image_max_bytes: string;
  llm_max_tokens_field: string;
  llm_reasoning_effort: string;
  llm_supports_tools: string;
  llm_supports_vision: string;
  llm_image_remote_url_only: string;
  qq_app_id: string;
  qq_app_secret: string;
  qq_msg_type: string;
  feishu_app_id: string;
  feishu_app_secret: string;
  tg_bot_token: string;
  wechat_token: string;
  wechat_base_url: string;
  wechat_cdn_base_url: string;
  wechat_account_id: string;
  search_brave_key: string;
  search_provider: string;
  search_bocha_key: string;
  search_tavily_key: string;
  search_http_allowlist: string;
  enabled_cap_groups: string;
  llm_visible_cap_groups: string;
  enabled_lua_modules: string;
  time_timezone: string;
};

/** Server-side configuration groups (must stay in sync with
 * CONFIG_FIELDS in http_server_config_api.c). */
export type ConfigGroup = 'wifi' | 'llm' | 'im' | 'search' | 'capabilities' | 'skills' | 'time';

export const GROUP_FIELDS: Record<ConfigGroup, (keyof AppConfig)[]> = {
  wifi: ['wifi_ssid', 'wifi_password', 'ap_ssid', 'ap_password', 'ap_behavior'],
  llm: [
    'llm_api_key',
    'llm_backend_type',
    'llm_endpoint_provider',
    'llm_model',
    'llm_base_url',
    'llm_auth_type',
    'llm_timeout_ms',
    'llm_max_tokens',
    'llm_default_image_max_bytes',
    'llm_max_tokens_field',
    'llm_reasoning_effort',
    'llm_supports_tools',
    'llm_supports_vision',
    'llm_image_remote_url_only',
  ],
  im: [
    'qq_app_id',
    'qq_app_secret',
    'qq_msg_type',
    'feishu_app_id',
    'feishu_app_secret',
    'tg_bot_token',
    'wechat_token',
    'wechat_base_url',
    'wechat_cdn_base_url',
    'wechat_account_id',
  ],
  search: [
    'search_provider',
    'search_bocha_key',
    'search_brave_key',
    'search_tavily_key',
    'search_http_allowlist',
  ],
  capabilities: ['enabled_cap_groups', 'llm_visible_cap_groups'],
  skills: ['enabled_lua_modules'],
  time: ['time_timezone'],
};

/** Sensitive NVS fields masked on GET (must stay in sync with
 * is_sensitive_config_field() in http_server_config_api.c). */
export const SECRET_CONFIG_FIELDS: readonly (keyof AppConfig)[] = [
  'wifi_password',
  'ap_password',
  'llm_api_key',
  'qq_app_secret',
  'feishu_app_secret',
  'tg_bot_token',
  'wechat_token',
  'search_brave_key',
  'search_tavily_key',
  'search_bocha_key',
];

/** Build a partial-write patch containing only keys whose values differ
 * from the baseline. Unchanged secrets are omitted so masked GET values
 * are never written back to NVS. */
export function diffConfigPatch(
  current: Partial<AppConfig>,
  baseline: Partial<AppConfig>,
): Partial<AppConfig> {
  const patch: Partial<AppConfig> = {};
  for (const key of Object.keys(current) as (keyof AppConfig)[]) {
    const next = current[key] ?? '';
    const prev = baseline[key] ?? '';
    if (next !== prev) {
      patch[key] = next;
    }
  }
  return patch;
}

export function blankConfig(): Partial<AppConfig> {
  return {};
}

export type QwenSettings = {
  enabled: boolean;
  api_key: string; // A mask on read; empty on write retains the stored key.
  ws_url: string;
  model: string;
  voice: string;
  custom_voice?: string;
  default_city?: string;
  amap_key?: string; // A mask on read; empty on write retains the stored key.
  vad_mode: 'semantic_vad' | 'server_vad';
  idle_seconds?: number;
};

export type QwenDiagnostics = {
  wake_state?: number;
  last_issue?: number;
  local_interrupts?: number;
  wake_cue_ms?: number;
  max_reply_ms?: number;
  max_buffer_ms?: number;
  max_stop_ms?: number;
  output_hz: number;
  connections: number;
  vad_interrupts: number;
  max_gap_ms: number;
  dropped_frames: number;
  stalls: number;
  stall_ms: number;
  worst_stall_ms: number;
  overflows: number;
};

export type QwenResponse = QwenSettings & {
  recovery_required: boolean;
  diagnostics?: QwenDiagnostics;
  running_voice?: string;
  running_custom_voice?: string;
  running_default_city?: string;
  running_vad_mode?: QwenSettings['vad_mode'] | '';
  running_idle_seconds?: number;
  restart_required?: boolean;
  wake_pending?: boolean;
  persona_pending?: boolean;
};

export type HeapInfo = {
  total: number;
  free: number;
  min_free: number;
  largest: number;
};

export type StatusInfo = {
  memory?: { internal: HeapInfo; psram: HeapInfo };
  readonly_reason?: string;
  qwen_state?: 'disabled' | 'unconfigured' | 'connecting' | 'ready' | 'error' | 'standby' | 'sleeping';
  /** Model selected at service start. Empty if inactive, absent on HTTP and older firmware. */
  qwen_model?: string;
  qwen_voice?: string;
  qwen_custom_voice?: string;
  qwen_wifi_modes?: boolean;
  qwen_reason?: string;
  qwen_https?: boolean;
  boot_id: string;
  wifi_connected: boolean;
  wifi_ssid?: string;
  wifi_has_password?: boolean;
  ip: string;
  ap_active: boolean;
  ap_ssid: string;
  ap_ip: string;
  wifi_mode: string;
  storage_base_path: string;
};

export type CapabilityItem = {
  group_id: string;
  display_name: string;
  default_llm_visible: boolean;
};

export type LuaModuleItem = {
  module_id: string;
  display_name: string;
};

export type FileEntry = {
  name: string;
  path: string;
  is_dir: boolean;
  size: number;
};

export type WechatLoginStatus = {
  ok?: boolean;
  active?: boolean;
  completed?: boolean;
  configured?: boolean;
  session_key?: string;
  status?: string;
  message?: string;
  qr_data_url?: string;
  /** Returned only when `completed=true` – the actual WeChat token. The
   * frontend must display this for user review and save it explicitly. */
  token?: string;
  account_id?: string;
  user_id?: string;
  base_url?: string;
};

async function parseError(response: Response, fallback: string): Promise<Error> {
  let text = '';
  try {
    text = await response.text();
  } catch {
    /* ignore */
  }
  if (text) {
    try {
      const parsed = JSON.parse(text);
      if (parsed && typeof parsed === 'object' && typeof parsed.error === 'string') {
        return new Error(parsed.error);
      }
    } catch {
      /* not JSON, return plain text */
    }
    return new Error(text);
  }
  return new Error(fallback);
}

async function request<T>(
  url: string,
  init: RequestInit | undefined,
  fallbackError: string,
): Promise<T> {
  const response = await fetch(url, {
    cache: 'no-store',
    ...init,
  });
  if (!response.ok) {
    throw await parseError(response, fallbackError);
  }
  const contentType = response.headers.get('Content-Type') || '';
  if (contentType.includes('application/json')) {
    return (await response.json()) as T;
  }
  return (await response.text()) as unknown as T;
}

export function fetchStatus(signal?: AbortSignal) {
  return request<StatusInfo>('/api/status', { signal }, 'Failed to load status');
}

function qwenEndpoint(
  path:
    | '/api/qwen-realtime'
    | '/api/qwen-wifi'
    | '/api/qwen-wifi/scan'
    | '/api/qwen/profile'
    | '/api/qwen/volume'
    | '/api/qwen/test-connection'
    | '/api/qwen/skills'
    | '/api/qwen/skill'
    | '/api/qwen/skill/run'
    | '/api/qwen/cli'
    | '/api/qwen/cli/events'
    | '/api/qwen/pins'
    | '/api/qwen/pins/reset'
    | '/api/qwen/bytecode'
    | '/api/qwen/server' = '/api/qwen-realtime',
) {
  if (window.location.protocol !== 'https:') throw new Error('Qwen settings require HTTPS');
  // Resolve against the device origin, independent of the page's base URL.
  return window.location.origin + path;
}

export type QwenSkillKind = 'root' | 'lib';

export type QwenSkillMeta = {
  kind: QwenSkillKind;
  name: string;
  size: number;
  builtin?: boolean;
  exposed: boolean;
  enabled: boolean;
  desc: string;
  caps: string[];
  params: Record<string, { type?: string; desc?: string; enum?: string[]; min?: number; max?: number }>;
  required: string[];
  bytecode_bytes?: number;
  bytecode_ok?: boolean;
  error?: string;
};

export type QwenSkillListResponse = {
  caps: string[];
  items: QwenSkillMeta[];
};

export type QwenSkillDetail = Omit<QwenSkillMeta, 'size'> & {
  source: string;
  size?: number;
};

export type QwenSkillRunResult = {
  ok: boolean;
  result: string;
  error: string;
  elapsed_ms: number;
  peak_bytes: number;
  bytecode_bytes?: number;
  bytecode_ok?: boolean;
  logs: string[];
};

export type QwenCliResponse = {
  ok: boolean;
  output?: string;
  queued?: boolean;
  id?: number;
  error?: string;
};

export type QwenCliEvent = {
  seq: number;
  from?: string;
  id?: number;
  reply?: string;
  text?: string;
};

export type QwenPinInfo = {
  pin: number;
  owner: string;
  id: number;
  mode: string;
  adc_ch: number;
  lane: number;
  script: string;
  readonly?: boolean;
};

export type QwenBytecodeStats = {
  ok: boolean;
  available: boolean;
  total_bytes: number;
  used_bytes: number;
  slots_total: number;
  slots_used: number;
  items: { kind: QwenSkillKind; name: string; bytecode_bytes: number; bytecode_ok: boolean; src_crc32: number; bc_crc32: number }[];
};

export type QwenServerConfig = {
  ok?: boolean;
  enabled: boolean;
  url: string;
  token: string;
  connected?: boolean;
};

export function fetchQwenSkills() {
  return request<QwenSkillListResponse>(
    qwenEndpoint('/api/qwen/skills'),
    { signal: AbortSignal.timeout(10000), redirect: 'error', cache: 'no-store' },
    'Failed to load Lua skills',
  );
}

export function fetchQwenSkill(kind: QwenSkillKind, name: string) {
  const qs = new URLSearchParams({ kind, name }).toString();
  return request<QwenSkillDetail>(
    qwenEndpoint('/api/qwen/skill') + '?' + qs,
    { signal: AbortSignal.timeout(10000), redirect: 'error', cache: 'no-store' },
    'Failed to load Lua source',
  );
}

export function saveQwenSkill(kind: QwenSkillKind, name: string, source: string) {
  return request<QwenSkillMeta & { ok: boolean; wake_pending?: boolean }>(
    qwenEndpoint('/api/qwen/skill'),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ kind, name, source }),
      signal: AbortSignal.timeout(10000),
      redirect: 'error',
    },
    'Failed to save Lua skill',
  );
}

export function deleteQwenSkill(kind: QwenSkillKind, name: string) {
  const qs = new URLSearchParams({ kind, name }).toString();
  return request<{ ok: boolean; wake_pending?: boolean }>(
    qwenEndpoint('/api/qwen/skill') + '?' + qs,
    { method: 'DELETE', signal: AbortSignal.timeout(10000), redirect: 'error' },
    'Failed to delete Lua file',
  );
}

export function runQwenSkill(name: string, args: Record<string, unknown>, source?: string) {
  return request<QwenSkillRunResult>(
    qwenEndpoint('/api/qwen/skill/run'),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(source !== undefined ? { name, args, source } : { name, args }),
      signal: AbortSignal.timeout(15000),
      redirect: 'error',
    },
    'Failed to run Lua skill',
  );
}

export function postQwenCli(cmd: string) {
  return request<QwenCliResponse>(
    qwenEndpoint('/api/qwen/cli'),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ cmd }),
      signal: AbortSignal.timeout(15000),
      redirect: 'error',
    },
    'Failed to execute CLI command',
  );
}

export function fetchQwenCliEvents(since: number) {
  return request<{ ok: boolean; seq: number; events: QwenCliEvent[] }>(
    qwenEndpoint('/api/qwen/cli/events') + '?since=' + encodeURIComponent(String(since)),
    { signal: AbortSignal.timeout(8000), redirect: 'error', cache: 'no-store' },
    'Failed to load CLI events',
  );
}

export function fetchQwenPins() {
  return request<{ ok: boolean; pins: QwenPinInfo[] }>(
    qwenEndpoint('/api/qwen/pins'),
    { signal: AbortSignal.timeout(8000), redirect: 'error', cache: 'no-store' },
    'Failed to load pin table',
  );
}

export function resetQwenPins() {
  return request<QwenCliResponse>(
    qwenEndpoint('/api/qwen/pins/reset'),
    { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{}', signal: AbortSignal.timeout(8000), redirect: 'error' },
    'Failed to reset pins',
  );
}

export function fetchQwenBytecode() {
  return request<QwenBytecodeStats>(
    qwenEndpoint('/api/qwen/bytecode'),
    { signal: AbortSignal.timeout(8000), redirect: 'error', cache: 'no-store' },
    'Failed to load bytecode stats',
  );
}

export function fetchQwenServer() {
  return request<QwenServerConfig>(
    qwenEndpoint('/api/qwen/server'),
    { signal: AbortSignal.timeout(8000), redirect: 'error', cache: 'no-store' },
    'Failed to load remote server config',
  );
}

export function saveQwenServer(body: { enabled: boolean; url: string; token?: string; clear_token?: boolean }) {
  return request<QwenServerConfig>(
    qwenEndpoint('/api/qwen/server'),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
      signal: AbortSignal.timeout(8000),
      redirect: 'error',
    },
    'Failed to save remote server config',
  );
}

// Never send a saved key mask or pass an untrusted response to the shared error renderer.
export function testQwenConnection(signal: AbortSignal, draft?: Pick<QwenSettings, 'ws_url' | 'api_key'>) {
  return fetch(qwenEndpoint('/api/qwen/test-connection'), {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(draft ? { ws_url: draft.ws_url, api_key: draft.api_key } : {}),
    cache: 'no-store', redirect: 'error', signal,
  });
}

const memoryBytes = import.meta.env.MODE === 'realtime' ? 128 : 96;
export const profileLimits = {
  soul: 240, relation: 120, care: 96,
  memory1: memoryBytes, memory2: memoryBytes, memory3: memoryBytes, memory4: memoryBytes,
};
if (import.meta.env.MODE === 'realtime') {
  Object.assign(profileLimits, {
    memory5: memoryBytes, memory6: memoryBytes, memory7: memoryBytes,
    memory8: memoryBytes, memory9: memoryBytes, memory10: memoryBytes,
  });
}
export type ProfileField = keyof typeof profileLimits | `memory${5 | 6 | 7 | 8 | 9 | 10}`;
export type ProfileVoice = 'Momo' | 'Cici' | 'Tina';
export type QwenProfile = Record<ProfileField, string> & {
  slot: number; revision: number | string; active: number; styles?: Record<ProfileVoice, string>;
};
export type ProfileRequest =
  | { op: 'read'; slot?: number }
  | (Omit<QwenProfile, 'active'> & { op: 'save'; activate: boolean; sourceSlot?: number });

// Keep personal content out of URLs, caches and the shared error-message path.
export function postQwenProfile(body: ProfileRequest, signal: AbortSignal) {
  return fetch(qwenEndpoint('/api/qwen/profile'), {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
    cache: 'no-store', redirect: 'error', signal,
  });
}

export type PersonaVoice = 'Momo' | 'Cici' | 'Tina' | 'Custom';
export type MemoryCurveItem = {
  id: string;
  text: string;
  created_at: number;
  last_seen_at: number;
  stability_h: number;
  recall_count: number;
  retention: number; // 0..100
  permanent: boolean;
};
export type QwenCharacterProfile = {
  revision: string;
  active: number;
  slot: number;
  character: string;
  growth: string;
  personas: Record<PersonaVoice, string>;
  relation: string;
  care: string;
  memories: MemoryCurveItem[];
};
export type ProfileV3Request =
  | { op: 'read'; slot?: number }
  | {
      op: 'save';
      slot: number;
      sourceSlot: number;
      revision: string;
      activate: boolean;
      character: string;
      growth: string;
      personas: Record<PersonaVoice, string>;
      relation: string;
      care: string;
    }
  | {
      op: 'memory_op';
      slot: number;
      revision: string;
      action: 'add' | 'pin' | 'reinforce' | 'delete';
      text?: string;
      id?: string;
    }
  | {
      op: 'clear_memories';
      slot: number;
      revision: string;
      scope: 'slot' | 'all';
    };

export function postQwenProfileV3(body: ProfileV3Request, signal: AbortSignal) {
  return fetch(qwenEndpoint('/api/qwen/profile'), {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
    cache: 'no-store',
    redirect: 'error',
    signal,
  });
}

export type VolumeState = { level: number; muted: boolean; saved: boolean };
export type VolumeUpdate = Partial<Pick<VolumeState, 'level' | 'muted'>>;

export function requestVolume(signal: AbortSignal, update?: VolumeUpdate) {
  const url = qwenEndpoint('/api/qwen/volume');
  const options: RequestInit = { signal, cache: 'no-store', redirect: 'error' };
  if (!update) return fetch(url, options);
  const { level, muted } = update;
  if ((level === undefined && muted === undefined) ||
      (level !== undefined && (!Number.isInteger(level) || level < 0 || level > 100)) ||
      (muted !== undefined && typeof muted !== 'boolean')) throw new Error('Invalid volume');
  return fetch(url, {
    ...options, method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ level, muted }),
  });
}

type RouterSettings = { wifi_ssid: string; wifi_password: string };
type HotspotSettings = { ap_ssid: string; ap_password: string };
export type QwenWifiSettings =
  | (RouterSettings & { mode?: 'sta' })
  | (RouterSettings & HotspotSettings & { mode: 'apsta' })
  | (HotspotSettings & { mode: 'ap'; confirm_ap_only: true });

export function scanQwenWifi() {
  return request<{ networks: unknown }>(
    qwenEndpoint('/api/qwen-wifi/scan'),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: '{}',
      signal: AbortSignal.timeout(20000),
      redirect: 'error',
    },
    'Failed to scan Wi-Fi networks',
  );
}

export function saveQwenWifi(settings: QwenWifiSettings) {
  return request<{ ok: boolean }>(
    qwenEndpoint('/api/qwen-wifi'),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(settings),
      signal: AbortSignal.timeout(10000),
      redirect: 'error',
    },
    'Failed to save Wi-Fi settings',
  );
}

export function fetchQwenSettings() {
  return request<QwenResponse>(
    qwenEndpoint(),
    { signal: AbortSignal.timeout(10000), redirect: 'error' },
    'Failed to load Qwen settings',
  );
}

export function saveQwenSettings(
  settings: QwenSettings, clearKey: boolean, clearAmapKey = false,
) {
  return request<QwenResponse>(
    qwenEndpoint(),
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        ...settings, clear_api_key: clearKey, clear_amap_key: clearAmapKey,
      }),
      signal: AbortSignal.timeout(10000),
      redirect: 'error',
    },
    'Failed to save Qwen settings',
  );
}

/** Fetch a subset of the configuration, filtered by group names. */
export function fetchConfigGroups(groups: ConfigGroup[] | 'all') {
  if (groups === 'all') {
    return request<Partial<AppConfig>>('/api/config', { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
  }
  if (groups.length === 0) {
    return Promise.resolve({} as Partial<AppConfig>);
  }
  const qs = 'groups=' + encodeURIComponent(groups.join(','));
  return request<Partial<AppConfig>>('/api/config?' + qs, { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
}

/** Fetch individual named fields (advanced). */
export function fetchConfigFields(fields: (keyof AppConfig)[]) {
  if (fields.length === 0) return Promise.resolve({} as Partial<AppConfig>);
  const qs = 'fields=' + encodeURIComponent(fields.join(','));
  return request<Partial<AppConfig>>('/api/config?' + qs, { signal: AbortSignal.timeout(10000) }, 'Failed to load config');
}

/** Partial save: only keys present in the patch are written; absent
 * keys remain untouched in NVS. */
export async function saveConfigPatch(patch: Partial<AppConfig>) {
  return request<{
    ok?: boolean;
    applied?: number;
    message?: string;
    error?: string;
  }>(
    '/api/config',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(patch),
    },
    'Failed to save config',
  );
}

export async function fetchCapabilities() {
  const data = await request<{ items: CapabilityItem[] }>(
    '/api/capabilities',
    undefined,
    'Failed to load capabilities',
  );
  return Array.isArray(data.items) ? data.items : [];
}

export async function fetchLuaModules() {
  const data = await request<{ items: LuaModuleItem[] }>(
    '/api/lua-modules',
    undefined,
    'Failed to load Lua modules',
  );
  return Array.isArray(data.items) ? data.items : [];
}

export async function fetchFileList(path: string, signal?: AbortSignal) {
  const data = await request<{ path: string; entries: FileEntry[] }>(
    '/api/files?path=' + encodeURIComponent(path),
    { signal },
    'Failed to load file list',
  );
  return data;
}

export async function fetchFileContent(path: string, options: { allowMissing?: boolean } = {}) {
  const response = await fetch('/files' + path, { cache: 'no-store' });
  if (!response.ok) {
    if (options.allowMissing && response.status === 404) {
      return { content: '', missing: true };
    }
    throw await parseError(response, 'Failed to load file');
  }
  return { content: await response.text(), missing: false };
}

export async function saveFileContent(path: string, content: string | Blob) {
  const body =
    content instanceof Blob ? content : new Blob([content], { type: 'text/plain; charset=utf-8' });
  return request<unknown>(
    '/api/files/upload?path=' + encodeURIComponent(path),
    { method: 'POST', body },
    'Failed to save file',
  );
}

export async function uploadFile(path: string, file: File) {
  return request<unknown>(
    '/api/files/upload?path=' + encodeURIComponent(path),
    { method: 'POST', body: file },
    'Failed to upload file',
  );
}

export async function createFolder(path: string, options: { recursive?: boolean } = {}) {
  const body: { path: string; recursive?: boolean } = { path };
  if (options.recursive) {
    body.recursive = true;
  }
  return request<unknown>(
    '/api/files/mkdir',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    },
    'Failed to create folder',
  );
}

export async function deletePath(path: string, options: { recursive?: boolean } = {}) {
  let url = '/api/files?path=' + encodeURIComponent(path);
  if (options.recursive) {
    url += '&recursive=1';
  }
  return request<unknown>(url, { method: 'DELETE' }, 'Failed to delete path');
}

function makeBlobBytes(size: number): BlobBytes {
  return new Uint8Array(new ArrayBuffer(size));
}

function tarHeader(name: string, size: number): BlobBytes {
  const buf = makeBlobBytes(TAR_BLOCK);
  const enc = new TextEncoder();
  const write = (offset: number, len: number, val: string) => {
    const bytes = enc.encode(val);
    buf.set(bytes.subarray(0, Math.min(bytes.length, len)), offset);
  };
  write(0, 100, name);
  write(100, 8, '0000644\0');
  write(108, 8, '0000000\0');
  write(116, 8, '0000000\0');
  write(124, 12, size.toString(8).padStart(11, '0') + '\0');
  write(136, 12, '00000000000\0');
  buf[156] = 48; // '0' = regular file
  // checksum placeholder (spaces)
  for (let i = 148; i < 156; i++) buf[i] = 32;
  let chksum = 0;
  for (const byte of buf) chksum += byte;
  write(148, 7, chksum.toString(8).padStart(6, '0') + '\0');
  buf[155] = 32;
  return buf;
}

type CollectedFile = { path: string; relativeName: string; size: number };

async function collectFiles(
  basePath: string,
  prefix: string,
  depth: number,
  result: CollectedFile[],
  signal?: AbortSignal,
): Promise<void> {
  if (depth > TAR_MAX_DEPTH || result.length >= TAR_MAX_FILES) return;
  signal?.throwIfAborted();
  const data = await fetchFileList(basePath, signal);
  for (const entry of data.entries ?? []) {
    signal?.throwIfAborted();
    if (result.length >= TAR_MAX_FILES) break;
    const name = prefix ? prefix + '/' + entry.name : entry.name;
    if (entry.is_dir) {
      await collectFiles(entry.path, name, depth + 1, result, signal);
    } else {
      result.push({ path: entry.path, relativeName: name, size: entry.size });
    }
  }
}

export async function downloadFolderTar(
  path: string,
  onProgress?: (done: number, total: number) => void,
  signal?: AbortSignal,
): Promise<Blob> {
  const files: CollectedFile[] = [];
  await collectFiles(path, '', 1, files, signal);
  if (files.length === 0) {
    throw new Error('No files found in directory');
  }

  const total = files.length;
  const parts: BlobPart[] = [];

  for (const [i, f] of files.entries()) {
    signal?.throwIfAborted();
    const resp = await fetch('/files' + f.path, { cache: 'no-store', signal });
    if (!resp.ok) throw new Error(`Failed to download ${f.path}`);
    const content: BlobBytes = new Uint8Array(await resp.arrayBuffer());

    parts.push(tarHeader(f.relativeName, content.length));
    parts.push(content);
    const pad = (TAR_BLOCK - (content.length % TAR_BLOCK)) % TAR_BLOCK;
    if (pad > 0) parts.push(makeBlobBytes(pad));

    onProgress?.(i + 1, total);
  }

  parts.push(makeBlobBytes(TAR_BLOCK * 2));
  return new Blob(parts, { type: 'application/x-tar' });
}

export async function startWechatLogin(accountId: string, force = true) {
  return request<WechatLoginStatus>(
    '/api/wechat/login/start',
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ account_id: accountId, force }),
    },
    'Failed to start WeChat login',
  );
}

export async function pollWechatLoginStatus() {
  return request<WechatLoginStatus>(
    '/api/wechat/login/status',
    undefined,
    'Failed to read WeChat login status',
  );
}

export async function cancelWechatLogin() {
  return request<WechatLoginStatus>(
    '/api/wechat/login/cancel',
    { method: 'POST' },
    'Failed to cancel WeChat login',
  );
}

export async function restartDevice() {
  return request<{ ok?: boolean; message?: string }>(
    '/api/restart',
    { method: 'POST', redirect: 'error', signal: AbortSignal.timeout(10000) },
    'Failed to restart device',
  );
}

export type WebImLink = { url: string; label: string };
export type WebImMessage = {
  seq: number;
  role: string;
  text: string;
  ts_ms?: number;
  links?: WebImLink[];
};

export type WebImStatusResponse = {
  ok?: boolean;
  bound?: boolean;
};

export async function fetchWebimStatus() {
  return request<WebImStatusResponse>(
    '/api/webim/status',
    undefined,
    'Failed to read Web IM status',
  );
}

/** Browser WebSocket URL for live assistant events (`CONFIG_HTTPD_WS_SUPPORT` must be enabled). */
export function webimWebSocketUrl(): string {
  if (typeof window === 'undefined') {
    return 'ws://127.0.0.1/ws/webim';
  }
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  return `${proto}//${window.location.host}/ws/webim`;
}

export type WebImSession = {
  session: string;
  title: string;
  source: string;
  chat_id: string;
  alias: string;
  activity_order: number;
  reply_channel: string;
  can_send: boolean;
  run_state: 'idle' | 'queued' | 'running';
};
export type WebImSessionPage = { items: WebImSession[]; has_more: boolean; next_cursor: number; boot_id: string };
export type WebImHistory = { delivery_state?: string; messages: WebImMessage[]; total: number; revision: number; has_more: boolean; next_before: number; run_state: WebImSession['run_state']; boot_id: string };

export function fetchWebimSessions(source = 'all', cursor = 0) {
  return request<WebImSessionPage>(`/api/webim/sessions?source=${encodeURIComponent(source)}&cursor=${cursor}`, { signal: AbortSignal.timeout(10000) }, 'Could not load conversations');
}
export function fetchWebimSession(id: string) {
  return request<WebImSession>(`/api/webim/sessions/${encodeURIComponent(id)}`, { signal: AbortSignal.timeout(10000) }, 'Conversation unavailable');
}
export function fetchWebimHistory(id: string, before = 0) {
  return request<WebImHistory>(`/api/webim/sessions/${encodeURIComponent(id)}/messages?before=${before}`, { signal: AbortSignal.timeout(10000) }, 'Could not load history');
}
export function createWebimSession() {
  return request<WebImSession>('/api/webim/sessions', { method: 'POST' }, 'Could not create conversation');
}
export function renameWebimSession(id: string, title: string) {
  return request<WebImSession>(`/api/webim/sessions/${encodeURIComponent(id)}`, { method: 'PATCH', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ title }) }, 'Could not rename conversation');
}
export function deleteWebimSession(id: string) {
  return request<{ ok: boolean }>(`/api/webim/sessions/${encodeURIComponent(id)}`, { method: 'DELETE' }, 'Could not delete conversation');
}
export function sendWebimMessage(session: string, messageId: string, text: string, files: string[] = []) {
  return request<{ run_id: number; boot_id: string }>('/api/webim/send', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ session, client_message_id: messageId, text, files }),
    signal: AbortSignal.timeout(15000),
  }, 'Could not send message');
}
