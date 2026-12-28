import { batch, createEffect, createMemo, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import {
  postQwenProfileV3,
  type PersonaVoice,
  type ProfileV3Request,
  type QwenCharacterProfile,
} from '../../api/client';
import { Button } from '../../components/ui/Button';
import { currentLocale } from '../../i18n';
import { configGeneration, reloadStatus } from '../../state/config';

const SLOTS = [1, 2, 3, 0];
const PERSONA_VOICES: { id: PersonaVoice; zh: string; en: string; hint: string }[] = [
  { id: 'Momo', zh: 'Momo · 茉兔', en: 'Momo', hint: '内置音色 01 · 默认自然灵动、偶尔嘴硬' },
  { id: 'Cici', zh: 'Cici · 绵绵', en: 'Cici', hint: '内置音色 02 · 默认温柔从容、善意轻腹黑' },
  { id: 'Tina', zh: 'Tina · 甜甜', en: 'Tina', hint: '内置音色 03 · 默认元气活泼、体贴放轻声' },
  { id: 'Custom', zh: 'Custom · 自定义（猫娘）', en: 'Custom (Catgirl)', hint: '自定义复刻音色独立人设 · 默认傲娇护短猫娘（喊主人/自称本喵、连读尾音啦喵/呢喵）' },
];

const LIMITS = { character: 240, growth: 192, persona: 384, relation: 120, care: 96, memory: 128 };
const utf8Bytes = (s: string) => new TextEncoder().encode(s).length;
const cleanLine = (s: string, max: number) =>
  typeof s === 'string' &&
  utf8Bytes(s) <= max &&
  !/[\x00-\x1f\x7f-\x9f\xad\u061c\u200b-\u200f\u2028-\u202e\u2060-\u206f\ud800-\udfff\ufeff]/u.test(s);

function formatStability(h: number): string {
  if (h >= 720) return `${Math.round(h / 24)}天`;
  if (h >= 24) return `${Math.round(h / 24)}天`;
  return `${h}h`;
}

export const RhodesProfileCard: Component<{
  voice: string;
  customVoice?: string;
  disabled: boolean;
  onDirty: (value: boolean) => void;
  onSaving: (value: boolean) => void;
  onMeta?: (meta: { revision: string; active: number } | undefined) => void;
}> = (props) => {
  const generation = configGeneration();
  const zh = () => currentLocale() === 'zh-cn';
  const activeVoiceSlot = createMemo<PersonaVoice>(() => {
    if (props.customVoice?.trim()) return 'Custom';
    if (props.voice === 'Cici' || props.voice === 'Tina') return props.voice;
    return 'Momo';
  });

  const [saved, setSaved] = createSignal<QwenCharacterProfile>();
  const [draft, setDraft] = createSignal<QwenCharacterProfile>();
  const [personaTab, setPersonaTab] = createSignal<PersonaVoice>(activeVoiceSlot());
  const [loading, setLoading] = createSignal(false);
  const [saving, setSaving] = createSignal(false);
  const [memInput, setMemInput] = createSignal('');
  const [notice, setNotice] = createSignal<{ kind: 'ok' | 'err'; text: string }>();

  createEffect(() => {
    setPersonaTab(activeVoiceSlot());
  });

  const dirty = createMemo(() => {
    const s = saved();
    const d = draft();
    if (!s || !d) return false;
    return (
      s.character !== d.character ||
      s.growth !== d.growth ||
      s.relation !== d.relation ||
      s.care !== d.care ||
      PERSONA_VOICES.some((v) => s.personas[v.id] !== d.personas[v.id])
    );
  });

  const invalid = createMemo(() => {
    const d = draft();
    if (!d) return true;
    return (
      !cleanLine(d.character, LIMITS.character) ||
      !cleanLine(d.growth, LIMITS.growth) ||
      !cleanLine(d.relation, LIMITS.relation) ||
      !cleanLine(d.care, LIMITS.care) ||
      PERSONA_VOICES.some((v) => !cleanLine(d.personas[v.id] ?? '', LIMITS.persona))
    );
  });

  const permanentCount = createMemo(() => (saved()?.memories ?? []).filter((m) => m.permanent).length);
  const shortCount = createMemo(() => (saved()?.memories ?? []).filter((m) => !m.permanent).length);
  const disabled = () => props.disabled || loading() || saving();

  let pending: AbortController | undefined;
  createEffect(() => props.onDirty(dirty()));
  createEffect(() => props.onSaving(saving()));
  createEffect(() => {
    const s = saved();
    props.onMeta?.(s ? { revision: String(s.revision), active: s.active } : undefined);
  });

  onCleanup(() => {
    pending?.abort();
    pending = undefined;
    props.onDirty(false);
    props.onSaving(false);
    props.onMeta?.(undefined);
  });

  const send = async (request: ProfileV3Request, successMsg?: string) => {
    if (disabled()) return;
    const controller = new AbortController();
    pending = controller;
    const timeout = window.setTimeout(() => controller.abort(), 12000);
    setNotice(undefined);
    if (request.op === 'read') setLoading(true);
    else setSaving(true);
    try {
      if (request.op !== 'read') {
        const status = await reloadStatus();
        if (pending !== controller || generation !== configGeneration()) return;
        if (!status.qwen_state || status.qwen_https !== true) throw new Error('HTTPS required');
      }
      const response = await postQwenProfileV3(request, controller.signal);
      if (pending !== controller || generation !== configGeneration()) return;
      if (!response.ok) {
        const msg =
          response.status === 409
            ? zh() ? '档案已被会话更新，请先点「重新读取」再保存。' : 'Profile changed; reload first.'
            : response.status === 503
              ? zh() ? '设备正在对话中，请等休眠后再修改档案。' : 'Device busy in voice turn.'
              : zh() ? `请求被拒绝（HTTP ${response.status}），请检查单行文字与字节上限。` : `Request failed (${response.status})`;
        setNotice({ kind: 'err', text: msg });
        return;
      }
      const next: QwenCharacterProfile = await response.json();
      if (pending !== controller || generation !== configGeneration()) return;
      batch(() => {
        setSaved(next);
        setDraft({
          ...next,
          personas: {
            Momo: next.personas?.Momo ?? '',
            Cici: next.personas?.Cici ?? '',
            Tina: next.personas?.Tina ?? '',
            Custom: next.personas?.Custom ?? '',
          },
          memories: next.memories ?? [],
        });
        if (successMsg) setNotice({ kind: 'ok', text: successMsg });
      });
    } catch {
      if (pending === controller) {
        setNotice({ kind: 'err', text: zh() ? '无法读取或保存档案，请确认 HTTPS 连接与固件版本。' : 'Profile request failed.' });
      }
    } finally {
      window.clearTimeout(timeout);
      if (pending === controller) {
        pending = undefined;
        setLoading(false);
        setSaving(false);
      }
    }
  };

  let autoLoaded = false;
  createEffect(() => {
    if (!autoLoaded && !props.disabled && !saved() && !loading()) {
      autoLoaded = true;
      void send({ op: 'read' });
    }
  });

  const switchSlot = (slot: number) => {
    if (dirty() && !window.confirm(zh() ? '当前档案有未保存修改，确定放弃并切换？' : 'Discard unsaved edits?')) return;
    void send({ op: 'read', slot });
  };

  const handleSave = (activate: boolean) => {
    const d = draft();
    const s = saved();
    if (!d || !s || invalid()) return;
    void send(
      {
        op: 'save',
        slot: d.slot,
        sourceSlot: d.slot,
        revision: String(s.revision),
        activate,
        character: d.character,
        growth: d.growth,
        personas: d.personas,
        relation: d.slot ? d.relation : '',
        care: d.slot ? d.care : '',
      },
      activate
        ? zh() ? '人设与性格档案已保存并切换，下次唤醒生效。' : 'Saved & switched.'
        : zh() ? '人设与性格档案已保存，下次唤醒生效。' : 'Saved.',
    );
  };

  const runMemOp = (action: 'add' | 'pin' | 'reinforce' | 'delete', id?: string) => {
    const s = saved();
    if (!s || !s.slot) return;
    const text = action === 'add' || (action === 'pin' && !id) ? memInput().trim() : undefined;
    if ((action === 'add' || (action === 'pin' && !id)) && (!text || !cleanLine(text, LIMITS.memory))) {
      setNotice({ kind: 'err', text: zh() ? '请输入单行记忆（≤128 字节，不含敏感凭据）。' : 'Invalid memory text.' });
      return;
    }
    void send(
      { op: 'memory_op', slot: s.slot, revision: String(s.revision), action, text, id },
      action === 'delete'
        ? zh() ? '已删除该条记忆。' : 'Memory deleted.'
        : action === 'pin'
          ? zh() ? '已设为永久记忆并写入外部 Flash。' : 'Pinned to permanent Flash.'
          : action === 'reinforce'
            ? zh() ? '记忆已强化，稳定度提升。' : 'Memory reinforced.'
            : zh() ? '已写入短期记忆（按艾宾浩斯曲线演进）。' : 'Added to short-term memory.',
    ).then(() => {
      if (action === 'add' || (action === 'pin' && !id)) setMemInput('');
    });
  };

  const handleClearMemories = (scope: 'slot' | 'all') => {
    const s = saved();
    if (!s) return;
    const prompt =
      scope === 'all'
        ? zh()
          ? '确认一键清除【全部成员】的所有短期与永久记忆（含外部 Flash 与跨唤醒缓存）？核心性格底色与四音色人设将保留。'
          : 'Clear ALL memories across all profiles? Character and personas will be kept.'
        : zh()
          ? `确认清空【成员 ${s.slot}】的所有短期与永久记忆？`
          : `Clear all memories for Profile ${s.slot}?`;
    if (!window.confirm(prompt)) return;
    void send(
      { op: 'clear_memories', slot: s.slot, revision: String(s.revision), scope },
      scope === 'all'
        ? zh() ? '已一键清空全部成员的所有短期与永久记忆。' : 'All memories cleared.'
        : zh() ? `已清空成员 ${s.slot} 的全部记忆。` : 'Slot memories cleared.',
    );
  };

  const slotLabel = (slot: number) => (slot ? (zh() ? `成员 ${slot}` : `Profile ${slot}`) : zh() ? '访客' : 'Guest');

  return (
    <div class="rh-persona-v3">
      <div class="rh-card-gold rh-p3-top">
        <div class="rh-p3-head">
          <div>
            <span class="rh-hud-tag">CHARACTER × PERSONA × EBBINGHAUS MEMORY</span>
            <h2>{zh() ? '人设与性格档案' : 'Persona & Character Archive'}</h2>
            <p class="rh-p3-sub">
              {zh()
                ? '表面人设随音色切换（可高冷/腹黑/猫娘），内在性格由底色与长期记忆塑造，所有面具皆服从善良底色。'
                : 'Surface personas vary per voice while core character stays anchored and grows with memory.'}
            </p>
          </div>
          <div class="rh-p3-actions">
            <Button class="qc-tool" disabled={disabled()} onClick={() => void send({ op: 'read', slot: draft()?.slot })}>
              {loading() ? '...' : zh() ? '重新读取' : 'Reload'}
            </Button>
            <Button
              class="qc-tool rh-btn-danger"
              disabled={disabled() || !saved()}
              onClick={() => handleClearMemories('all')}
            >
              {zh() ? '一键清除所有记忆' : 'Clear All Memories'}
            </Button>
          </div>
        </div>

        <Show when={notice()}>
          {(n) => <div class={`rh-p3-notice ${n().kind}`}>{n().text}</div>}
        </Show>

        <div class="rh-p3-slots">
          <For each={SLOTS}>
            {(slot) => (
              <button
                type="button"
                class="rh-skills-subtab"
                classList={{ active: draft()?.slot === slot }}
                disabled={disabled()}
                onClick={() => switchSlot(slot)}
              >
                {slotLabel(slot)}
                <Show when={saved()?.active === slot}>
                  <span class="rh-p3-active-dot"> ●</span>
                </Show>
              </button>
            )}
          </For>
        </div>
      </div>

      <Show when={draft()}>
        {(d) => (
          <>
            <div class="rh-p3-grid">
              <section class="rh-card-gold rh-p3-card">
                <div class="rh-p3-card-head">
                  <strong>{zh() ? '01 // 内在性格底色（跨音色共享 · 不可违背）' : '01 // Core Character'}</strong>
                  <span>{`${utf8Bytes(d().character)} / ${LIMITS.character} B`}</span>
                </div>
                <textarea
                  class="rh-p3-textarea"
                  rows={3}
                  value={d().character}
                  disabled={disabled()}
                  onInput={(e) => setDraft({ ...d(), character: e.currentTarget.value })}
                />
                <div class="rh-p3-card-head">
                  <strong>{zh() ? '性格成长轨迹（依托记忆塑造）' : 'Character Growth'}</strong>
                  <span>{`${utf8Bytes(d().growth)} / ${LIMITS.growth} B`}</span>
                </div>
                <textarea
                  class="rh-p3-textarea"
                  rows={2}
                  value={d().growth}
                  disabled={disabled()}
                  onInput={(e) => setDraft({ ...d(), growth: e.currentTarget.value })}
                />

                <Show when={d().slot > 0} fallback={<p class="rh-p3-hint">{zh() ? '访客模式下不带入私人关系，也不会记录任何个人记忆。' : 'Guest mode saves no personal memories.'}</p>}>
                  <div class="rh-p3-card-head">
                    <strong>{zh() ? `面对「${slotLabel(d().slot)}」的关系定位` : 'Relationship'}</strong>
                    <span>{`${utf8Bytes(d().relation)} / ${LIMITS.relation} B`}</span>
                  </div>
                  <input
                    class="rh-skills-input"
                    value={d().relation}
                    disabled={disabled()}
                    placeholder={zh() ? '例如：最信任的日常搭档、在父母面前是乖宝宝' : 'Relationship context'}
                    onInput={(e) => setDraft({ ...d(), relation: e.currentTarget.value })}
                  />
                  <div class="rh-p3-card-head">
                    <strong>{zh() ? '情绪与陪伴偏好' : 'Emotional Care'}</strong>
                    <span>{`${utf8Bytes(d().care)} / ${LIMITS.care} B`}</span>
                  </div>
                  <input
                    class="rh-skills-input"
                    value={d().care}
                    disabled={disabled()}
                    placeholder={zh() ? '例如：对方疲惫时先倾听安慰，少讲大道理' : 'Care preference'}
                    onInput={(e) => setDraft({ ...d(), care: e.currentTarget.value })}
                  />
                </Show>
              </section>

              <section class="rh-card-cyan rh-p3-card">
                <div class="rh-p3-card-head">
                  <strong>{zh() ? '02 // 四音色独立表面人设（互不串味）' : '02 // Per-Voice Persona Masks'}</strong>
                  <span class="rh-skill-tag exposed">{`当前生效: ${activeVoiceSlot()}`}</span>
                </div>
                <div class="rh-p3-voice-tabs">
                  <For each={PERSONA_VOICES}>
                    {(v) => (
                      <button
                        type="button"
                        class="rh-skills-pill"
                        classList={{ active: personaTab() === v.id }}
                        onClick={() => setPersonaTab(v.id)}
                      >
                        {zh() ? v.zh : v.en}
                        {activeVoiceSlot() === v.id ? ' ★' : ''}
                      </button>
                    )}
                  </For>
                </div>
                <Show when={PERSONA_VOICES.find((v) => v.id === personaTab())}>
                  {(cur) => (
                    <>
                      <p class="rh-p3-hint">{cur().hint}</p>
                      <div class="rh-p3-card-head">
                        <span>{zh() ? `${cur().id} 表面人设与口癖（留空恢复内置默认）` : `${cur().id} persona`}</span>
                        <span>{`${utf8Bytes(d().personas[cur().id] ?? '')} / ${LIMITS.persona} B`}</span>
                      </div>
                      <textarea
                        class="rh-p3-textarea"
                        rows={5}
                        value={d().personas[cur().id] ?? ''}
                        disabled={disabled()}
                        onInput={(e) =>
                          setDraft({
                            ...d(),
                            personas: { ...d().personas, [cur().id]: e.currentTarget.value },
                          })
                        }
                      />
                    </>
                  )}
                </Show>
                <div class="rh-p3-savebar">
                  <Button class="qc-tool rh-btn-outline-gold" disabled={disabled() || invalid() || !dirty()} onClick={() => handleSave(false)}>
                    {saving() ? '保存中…' : zh() ? '保存性格与四音色人设' : 'Save Changes'}
                  </Button>
                  <Show when={saved()?.active !== d().slot}>
                    <Button class="qc-tool" disabled={disabled() || invalid()} onClick={() => handleSave(true)}>
                      {zh() ? `保存并切换到${slotLabel(d().slot)}` : 'Save & Activate'}
                    </Button>
                  </Show>
                </div>
              </section>
            </div>

            <Show when={d().slot > 0}>
              <section class="rh-card-cyan rh-p3-mem-panel">
                <div class="rh-p3-head">
                  <div>
                    <strong>{zh() ? `03 // 艾宾浩斯记忆库 · ${slotLabel(d().slot)}（外部 Flash 持久化）` : '03 // Ebbinghaus Memory Curve'}</strong>
                    <p class="rh-p3-sub">
                      {zh()
                        ? `永久记忆 ${permanentCount()} 条（永不遗忘） · 短期记忆 ${shortCount()} 条（按 R=e^(-t/S) 遗忘，反复提及 ≥5 次自动晋升永久）`
                        : `Permanent: ${permanentCount()} · Short-term: ${shortCount()}`}
                    </p>
                  </div>
                  <div class="rh-p3-actions">
                    <Button class="qc-tool rh-btn-danger" disabled={disabled() || !(saved()?.memories?.length)} onClick={() => handleClearMemories('slot')}>
                      {zh() ? `清空${slotLabel(d().slot)}记忆` : 'Clear Slot Memories'}
                    </Button>
                  </div>
                </div>

                <div class="rh-p3-mem-add">
                  <input
                    class="rh-skills-input"
                    value={memInput()}
                    disabled={disabled()}
                    placeholder={zh() ? '手动新增一条记忆（≤128 字节，聊天时也会自动记录与强化）' : 'Add memory fact...'}
                    onInput={(e) => setMemInput(e.currentTarget.value)}
                    onKeyDown={(e) => e.key === 'Enter' && runMemOp('add')}
                  />
                  <Button class="qc-tool" disabled={disabled() || !memInput().trim()} onClick={() => runMemOp('add')}>
                    {zh() ? '+ 记为短期' : '+ Short-Term'}
                  </Button>
                  <Button class="qc-tool rh-btn-outline-gold" disabled={disabled() || !memInput().trim()} onClick={() => runMemOp('pin')}>
                    {zh() ? '★ 永久记住' : '★ Permanent'}
                  </Button>
                </div>

                <div class="rh-p3-mem-list">
                  <For
                    each={saved()?.memories ?? []}
                    fallback={<div class="rh-skills-empty">{zh() ? '暂无记忆。聊天内容会自动按艾宾浩斯遗忘曲线沉淀在这里，反复提及会自动晋升永久记忆。' : 'No memories yet.'}</div>}
                  >
                    {(m) => (
                      <div class="rh-p3-mem-row" classList={{ perm: m.permanent }}>
                        <div class="rh-p3-mem-main">
                          <div class="rh-p3-mem-top">
                            <span class="rh-skill-tag" classList={{ lib: m.permanent, exposed: !m.permanent }}>
                              {m.permanent ? (zh() ? '★ 永久记忆 · FLASH' : 'PERMANENT') : zh() ? `短期 · 保持率 ${m.retention}%` : `SHORT ${m.retention}%`}
                            </span>
                            <span class="rh-skill-bytes">
                              {m.permanent
                                ? zh() ? `累计强化 ${m.recall_count} 次` : `recalls ×${m.recall_count}`
                                : zh() ? `稳定度 ${formatStability(m.stability_h)} · 提及 ${m.recall_count}/5 次` : `S=${m.stability_h}h · ×${m.recall_count}/5`}
                            </span>
                          </div>
                          <p class="rh-p3-mem-text">{m.text}</p>
                          <Show when={!m.permanent}>
                            <div class="rh-p3-bar-track">
                              <div class="rh-p3-bar-fill" style={{ width: `${Math.max(4, Math.min(100, m.retention))}%` }} />
                            </div>
                          </Show>
                        </div>
                        <div class="rh-p3-mem-ops">
                          <Show when={!m.permanent}>
                            <button type="button" class="rh-skills-pill" disabled={disabled()} onClick={() => runMemOp('reinforce', m.id)}>
                              {zh() ? '强化 +1' : '+1'}
                            </button>
                            <button type="button" class="rh-skills-pill active" disabled={disabled()} onClick={() => runMemOp('pin', m.id)}>
                              {zh() ? '转永久' : 'Pin'}
                            </button>
                          </Show>
                          <button type="button" class="rh-skills-pill" disabled={disabled()} onClick={() => runMemOp('delete', m.id)}>
                            {zh() ? '删' : 'Del'}
                          </button>
                        </div>
                      </div>
                    )}
                  </For>
                </div>
              </section>
            </Show>
          </>
        )}
      </Show>
    </div>
  );
};
