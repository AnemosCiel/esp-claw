import { batch, createEffect, createMemo, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import {
  postQwenProfile,
  profileLimits,
  type ProfileField,
  type ProfileRequest,
  type ProfileVoice,
  type QwenProfile,
} from '../../api/client';
import { Button } from '../../components/ui/Button';
import { TextArea } from '../../components/ui/FormField';
import { currentLocale, t, tf, type TKey } from '../../i18n';
import { configGeneration, reloadStatus } from '../../state/config';

const fields = Object.keys(profileLimits) as ProfileField[];
const memories = fields.filter((key) => key.startsWith('memory'));
const slots = [1, 2, 3, 0];
const voices: ProfileVoice[] = ['Momo', 'Cici', 'Tina'];
const slotName = (slot: number) => (slot ? tf('qwenProfileSlot', { slot }) : t('qwenProfileGuest'));
const bytes = (value: string) => new TextEncoder().encode(value).length;
const limit = (key: ProfileField | ProfileVoice) =>
  key in profileLimits ? profileLimits[key as keyof typeof profileLimits] : 96;
const valid = (key: ProfileField | ProfileVoice, value: string) =>
  typeof value === 'string' &&
  bytes(value) <= limit(key) &&
  !/[\x00-\x1f\x7f-\x9f\xad\u061c\u200b-\u200f\u2028-\u202e\u2060-\u206f\ud800-\udfff\ufeff]/u.test(value);

function validRevision(value: unknown) {
  return (
    typeof value === 'string' &&
    /^(0|[1-9][0-9]{0,19})$/.test(value) &&
    BigInt(value) <= 0xffffffffffffffffn
  );
}

function validReply(p: QwenProfile, request: ProfileRequest, active?: number) {
  if (!p?.styles) return false;
  return (
    p &&
    Object.keys(p).length === fields.length + 4 &&
    Object.keys(p.styles).length === voices.length &&
    voices.every((voice) => valid(voice, p.styles![voice])) &&
    slots.includes(p.slot) &&
    slots.includes(p.active) &&
    p.slot === (request.slot ?? p.active) &&
    validRevision(p.revision) &&
    fields.every((key) => valid(key, p[key]) && (p.slot || key === 'soul' || !p[key])) &&
    (request.op === 'read' ||
      (p.active === (request.activate ? p.slot : active) &&
        BigInt(p.revision) === BigInt(request.revision) + 1n &&
        fields.every((key) => p[key] === request[key]) &&
        voices.every((voice) => p.styles?.[voice] === request.styles?.[voice])))
  );
}

export const RhodesProfileCard: Component<{
  voice: string;
  disabled: boolean;
  onDirty: (value: boolean) => void;
  onSaving: (value: boolean) => void;
  onMeta?: (meta: { revision: string; active: number } | undefined) => void;
}> = (props) => {
  const generation = configGeneration();
  const zh = () => currentLocale() === 'zh-cn';
  const [saved, setSaved] = createSignal<QwenProfile>();
  const [draft, setDraft] = createSignal<QwenProfile>();
  const [loading, setLoading] = createSignal(false);
  const [saving, setSaving] = createSignal(false);
  const [notice, setNotice] = createSignal<TKey>();
  const [conflict, setConflict] = createSignal(false);

  const selected = () => voices.find((voice) => voice === props.voice && draft()?.styles);
  const dirty = createMemo(
    () =>
      fields.some((key) => saved()?.[key] !== draft()?.[key]) ||
      voices.some((voice) => saved()?.styles?.[voice] !== draft()?.styles?.[voice]),
  );
  const invalidStyle = () =>
    voices.find((voice) => draft()?.styles && !valid(voice, draft()!.styles![voice]));
  const disabled = () => props.disabled || loading() || saving();
  const duplicate = () => {
    const values = memories.map((key) => draft()?.[key]).filter(Boolean);
    return values.length !== new Set(values).size;
  };
  const invalid = () =>
    conflict() ||
    duplicate() ||
    !!invalidStyle() ||
    !draft() ||
    fields.some((key) => !valid(key, draft()![key]));
  const filledMemories = createMemo(() => memories.filter((key) => !!draft()?.[key]).length);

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

  const send = async (request: ProfileRequest) => {
    if (disabled()) return;
    const controller = new AbortController();
    pending = controller;
    const timeout = window.setTimeout(() => controller.abort(), 10000);
    setNotice(undefined);
    if (request.op === 'save') setSaving(true);
    else setLoading(true);
    try {
      if (request.op === 'save') {
        const status = await reloadStatus();
        if (pending !== controller || generation !== configGeneration()) return;
        if (!status.qwen_state || status.qwen_https !== true) throw new Error();
      }
      const response = await postQwenProfile(request, controller.signal);
      if (pending !== controller || generation !== configGeneration()) return;
      if (!response.ok) {
        if (response.status === 409) setConflict(true);
        setNotice(
          response.status === 409
            ? 'qwenProfileConflict'
            : response.status === 503
              ? 'qwenProfileBusy'
              : [404, 405].includes(response.status)
                ? 'qwenProfileOld'
                : response.status === 400
                  ? 'qwenProfileInvalid'
                  : 'qwenProfileError',
        );
        return;
      }
      const next: QwenProfile = await response.json();
      if (pending !== controller || generation !== configGeneration()) return;
      if (!validReply(next, request, saved()?.active)) throw new Error();
      if (controller.signal.aborted || BigInt(next.revision) < BigInt(saved()?.revision ?? 0)) {
        throw new Error();
      }
      batch(() => {
        setSaved(next);
        setDraft(next);
        setConflict(false);
        if (request.op === 'save') setNotice('qwenProfileSaved');
      });
    } catch {
      if (pending === controller) setNotice('qwenProfileError');
    } finally {
      window.clearTimeout(timeout);
      if (pending === controller) {
        pending = undefined;
        setLoading(false);
        setSaving(false);
      }
    }
  };

  // Dedicated #persona sub-page loads the active profile as soon as controls are enabled.
  let autoLoaded = false;
  createEffect(() => {
    if (!autoLoaded && !props.disabled && !saved() && !loading()) {
      autoLoaded = true;
      void send({ op: 'read' });
    }
  });

  const discard = () => !dirty() || window.confirm(t('qwenProfileDiscard'));
  const view = (slot?: number) => {
    if (discard()) void send({ op: 'read', slot });
  };
  const edit = (key: ProfileField | ProfileVoice, value: string) => {
    const current = draft()!;
    if (key in profileLimits) setDraft({ ...current, [key]: value });
    else setDraft({ ...current, styles: { ...current.styles!, [key]: value } });
    if (!conflict()) setNotice(undefined);
  };
  const save = (activate: boolean) => {
    if (disabled() || invalid()) return;
    const { active, ...record } = draft()!;
    if (activate ? record.slot === active : !dirty()) return;
    const erased =
      fields.some((key) => saved()![key] && !record[key]) ||
      voices.some((voice) => saved()?.styles?.[voice] && !record.styles?.[voice]);
    if (erased && !window.confirm(t('qwenProfileErase'))) return;
    if (activate && !window.confirm(tf('qwenProfileConfirm', { slot: slotName(record.slot) }))) return;
    const sourceSlot = saved()!.slot;
    if (record.slot !== sourceSlot) return;
    void send({ op: 'save', ...record, sourceSlot, activate });
  };

  const Entry: Component<{
    field: ProfileField | ProfileVoice;
    label: string;
    indexTag?: string;
    rows?: number;
  }> = (entry) => {
    const value = () =>
      (entry.field in profileLimits
        ? draft()?.[entry.field as ProfileField]
        : draft()?.styles?.[entry.field as ProfileVoice]) ?? '';
    return (
      <div
        class="qc-profile-entry rh-mem-slot"
        classList={{ 'rh-mem-slot-filled': !!value(), 'rh-mem-slot-indexed': !!entry.indexTag }}
        data-field={entry.field}
      >
        <Show when={entry.indexTag}>
          <span class="rh-mem-idx" aria-hidden="true">
            {entry.indexTag}
          </span>
        </Show>
        <TextArea
          rows={entry.rows ?? (entry.field === 'soul' ? 4 : 2)}
          label={entry.label}
          aria-label={entry.label}
          spellcheck="false"
          autocomplete="off"
          autocapitalize="off"
          value={value()}
          onInput={(event) => edit(entry.field, event.currentTarget.value)}
          hint={tf('qwenProfileBytes', { used: bytes(value()), limit: limit(entry.field) })}
          error={!valid(entry.field, value()) && t('qwenProfileInvalid')}
        />
        <Button
          class="qc-tool rh-clear-btn"
          aria-label={t('qwenProfileClear') + ' ' + entry.label}
          disabled={!value()}
          onClick={() => edit(entry.field, '')}
        >
          {t('qwenProfileClear')}
        </Button>
      </div>
    );
  };

  return (
    <section class="qc-panel qc-profile rh-card-gold rh-archive-full">
      <div class="rh-archive-topbar">
        <div class="qc-profile-tabs rh-member-tabs">
          <For each={slots}>
            {(slot) => (
              <Button
                class="qc-tool rh-member-tab"
                classList={{ 'rh-member-active-slot': saved()?.active === slot }}
                aria-pressed={saved()?.slot === slot}
                disabled={disabled()}
                onClick={() => view(slot)}
              >
                {slotName(slot)}
                <Show when={saved()?.active === slot}>
                  <span class="rh-tab-active-note"> · {zh() ? '使用中' : 'Active'}</span>
                </Show>
              </Button>
            )}
          </For>
        </div>

        <div class="rh-archive-top-right">
          <Show when={saved()}>
            <span class="rh-rev-pill">
              ACTIVE: {slotName(saved()!.active)} · REV #{String(saved()!.revision)}
            </span>
          </Show>
          <Button class="qc-tool" disabled={disabled()} onClick={() => view(saved()?.slot)}>
            ↻ {t('qwenProfileReload')}
          </Button>
        </div>
      </div>

      <p class="qc-warning rh-privacy-note">{t('qwenProfilePrivacy')}</p>

      <Show
        when={saved()}
        fallback={
          <div class="rh-loading-box">
            {loading() ? t('statusLoading') : notice() ? t(notice()!) : t('statusLoading')}
          </div>
        }
      >
        <fieldset class="rh-archive-fieldset" disabled={disabled()}>
          <div class="rh-archive-two-col">
            {/* Left Column: 01 Soul & Voice Styles (Hot-Saveable) + 02 Relation & Care (Standby) */}
            <div class="rh-archive-col-left">
              <div class="rh-archive-group rh-hot-block">
                <div class="rh-group-head">
                  <h3>01 // {zh() ? '人格底色与音色语气' : 'Soul & Voice Style'}</h3>
                  <span class="rh-badge-cyan">
                    ● {zh() ? '通话中可热保存' : 'Hot-saveable during call'}
                  </span>
                </div>
                <Show when={selected()} keyed>
                  {(voice) => (
                    <div class="qc-profile-style">
                      <Entry field={voice} label={tf('qwenProfileStyle', { voice })} rows={2} />
                      <p class="qc-note">{tf('qwenProfileStyleHint', { voice })}</p>
                    </div>
                  )}
                </Show>
                <Show when={invalidStyle()}>
                  {(voice) => (
                    <p class="qc-warning">{tf('qwenProfileStyleInvalid', { voice: voice() })}</p>
                  )}
                </Show>
                <Entry field="soul" label={t('qwenProfileSoul')} rows={4} />
              </div>

              <div class="rh-archive-group rh-standby-block">
                <div class="rh-group-head">
                  <h3>02 // {zh() ? '人物关系与陪伴偏好' : 'Relation & Care'}</h3>
                  <span class="rh-badge-gold">{zh() ? '待机状态保存' : 'Standby save'}</span>
                </div>
                <p class="qc-note">{t('qwenProfileManual')}</p>
                <Show
                  when={saved()!.slot !== 0}
                  fallback={<p class="qc-note">{t('qwenProfileGuestHint')}</p>}
                >
                  <Entry field="relation" label={t('qwenProfileRelation')} rows={2} />
                  <Entry field="care" label={t('qwenProfileCare')} rows={3} />
                  <p class="qc-note">{t('qwenProfileCareHint')}</p>
                </Show>
              </div>
            </div>

            {/* Right Column: 03 2x5 Long-Term Memory Matrix (#01–#10) */}
            <div class="rh-archive-col-right">
              <div class="rh-group-head">
                <h3>03 // {zh() ? '长期记忆矩阵（10 编号槽位 · 待机保存）' : 'Long-term Memory Matrix (10 Slots)'}</h3>
                <Show when={saved()!.slot !== 0}>
                  <span class="rh-mem-counter">
                    {zh()
                      ? `已写入 ${filledMemories()} / 10 槽 · 每槽上限 128 B`
                      : `${filledMemories()} / 10 used · 128 B max`}
                  </span>
                </Show>
              </div>

              <Show
                when={saved()!.slot !== 0}
                fallback={
                  <div class="rh-guest-matrix-note">
                    <p>{t('qwenProfileGuestHint')}</p>
                  </div>
                }
              >
                <div class="rh-memory-matrix">
                  <For each={memories}>
                    {(key, i) => (
                      <Entry
                        field={key}
                        indexTag={`#${String(i() + 1).padStart(2, '0')}`}
                        label={tf('qwenProfileMemory', { index: i() + 1 })}
                        rows={2}
                      />
                    )}
                  </For>
                </div>
                <Show when={duplicate()}>
                  <p class="qc-warning">{t('qwenProfileDuplicate')}</p>
                </Show>
                <p class="qc-note">{t('qwenProfileRemember')}</p>
              </Show>
            </div>
          </div>

          <div class="rh-hazard-footer">
            <div class="rh-hazard-bar" aria-hidden="true" />
            <div class="rh-footer-inner">
              <p class="qc-note">{t('qwenProfileCloud')}</p>
              <div class="rh-archive-actions">
                <Show when={saved()!.slot !== saved()!.active}>
                  <Button
                    class="qc-tool qc-profile-use rh-btn-outline-gold"
                    disabled={invalid()}
                    onClick={() => save(true)}
                  >
                    {t('qwenProfileActivate')}
                  </Button>
                </Show>
                <Button
                  class="qc-tool rh-btn-commit"
                  disabled={!dirty() || invalid()}
                  onClick={() => save(false)}
                >
                  {t('qwenProfileSave')}
                </Button>
              </div>
            </div>
          </div>
        </fieldset>
      </Show>

      <div role="status" class={notice() === 'qwenProfileSaved' ? 'qc-connected' : 'qc-warning'}>
        {loading() || saving() ? t('statusLoading') : notice() && t(notice()!)}
      </div>
    </section>
  );
};
