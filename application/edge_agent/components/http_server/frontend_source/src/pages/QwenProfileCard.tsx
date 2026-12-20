import { batch, createEffect, createMemo, createSignal, For, onCleanup, Show, type Component } from 'solid-js';
import { postQwenProfile, profileLimits, type ProfileField, type ProfileRequest, type ProfileVoice, type QwenProfile } from '../api/client';
import { Button } from '../components/ui/Button';
import { TextArea } from '../components/ui/FormField';
import { t, tf, type TKey } from '../i18n';
import { configGeneration, reloadStatus } from '../state/config';

const fields = Object.keys(profileLimits) as ProfileField[];
const memories = import.meta.env.MODE === 'realtime'
  ? fields.filter((key) => key.startsWith('memory'))
  : ['memory1', 'memory2', 'memory3', 'memory4'] as const;
const slots = [1, 2, 3, 0];
const voices: ProfileVoice[] = ['Momo', 'Cici', 'Tina'];
const slotName = (slot: number) => slot ? tf('qwenProfileSlot', { slot }) : t('qwenProfileGuest');
const bytes = (value: string) => new TextEncoder().encode(value).length;
const limit = (key: ProfileField | ProfileVoice) => key in profileLimits
  ? profileLimits[key as keyof typeof profileLimits] : 96;
const valid = (key: ProfileField | ProfileVoice, value: string) =>
  typeof value === 'string' && bytes(value) <= limit(key) &&
  !/[\x00-\x1f\x7f-\x9f\xad\u061c\u200b-\u200f\u2028-\u202e\u2060-\u206f\ud800-\udfff\ufeff]/u.test(value);

// DATA always uses canonical decimal strings, including zero. NVS uses uint32.
function validRevision(value: unknown) {
  if (import.meta.env.MODE === 'realtime') {
    return typeof value === 'string' && /^(0|[1-9][0-9]{0,19})$/.test(value) && BigInt(value) <= 0xffffffffffffffffn;
  }
  if (typeof value === 'number') return Number.isInteger(value) && value >= 0 && value <= 0xffffffff;
  return false;
}

function validReply(p: QwenProfile, request: ProfileRequest, active?: number) {
  if (import.meta.env.MODE === 'realtime' && !p?.styles) return false;
  return p && Object.keys(p).length === fields.length + (p.styles ? 4 : 3) &&
    (p.styles === undefined || (p.styles && Object.keys(p.styles).length === voices.length &&
      voices.every((voice) => valid(voice, p.styles![voice])))) &&
    slots.includes(p.slot) && slots.includes(p.active) && p.slot === (request.slot ?? p.active) &&
    validRevision(p.revision) &&
    fields.every((key) => valid(key, p[key]) && (p.slot || key === 'soul' || !p[key])) &&
    (request.op === 'read' || (p.active === (request.activate ? p.slot : active) &&
      BigInt(p.revision) === BigInt(request.revision) + 1n &&
      fields.every((key) => p[key] === request[key]) &&
      voices.every((voice) => p.styles?.[voice] === request.styles?.[voice])));
}

export const QwenProfileCard: Component<{
  voice: string;
  disabled: boolean;
  onDirty: (value: boolean) => void;
  onSaving: (value: boolean) => void;
}> = (props) => {
  const generation = configGeneration();
  const [open, setOpen] = createSignal(false);
  const [saved, setSaved] = createSignal<QwenProfile>();
  const [draft, setDraft] = createSignal<QwenProfile>();
  const [loading, setLoading] = createSignal(false);
  const [saving, setSaving] = createSignal(false);
  const [notice, setNotice] = createSignal<TKey>();
  const [conflict, setConflict] = createSignal(false);
  const selected = () => voices.find((voice) => voice === props.voice && draft()?.styles);
  const dirty = createMemo(() => fields.some((key) => saved()?.[key] !== draft()?.[key]) ||
    voices.some((voice) => saved()?.styles?.[voice] !== draft()?.styles?.[voice]));
  const invalidStyle = () => voices.find((voice) => draft()?.styles && !valid(voice, draft()!.styles![voice]));
  const disabled = () => props.disabled || loading() || saving();
  const duplicate = () => {
    const values = memories.map((key) => draft()?.[key]).filter(Boolean);
    return values.length !== new Set(values).size;
  };
  const invalid = () => conflict() || duplicate() || !!invalidStyle() || !draft() || fields.some((key) => !valid(key, draft()![key]));
  let pending: AbortController | undefined;
  createEffect(() => props.onDirty(dirty()));
  createEffect(() => props.onSaving(saving()));
  onCleanup(() => {
    pending?.abort();
    pending = undefined;
    props.onDirty(false);
    props.onSaving(false);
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
        setNotice(response.status === 409 ? 'qwenProfileConflict' :
          response.status === 503 ? 'qwenProfileBusy' :
          [404, 405].includes(response.status) ? 'qwenProfileOld' :
          response.status === 400 ? 'qwenProfileInvalid' : 'qwenProfileError');
        return;
      }
      const next: QwenProfile = await response.json();
      if (pending !== controller || generation !== configGeneration()) return;
      if (!validReply(next, request, saved()?.active)) throw new Error();
      if (import.meta.env.MODE === 'realtime' &&
          (controller.signal.aborted || BigInt(next.revision) < BigInt(saved()?.revision ?? 0))) throw new Error();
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

  const discard = () => !dirty() || window.confirm(t('qwenProfileDiscard'));
  const view = (slot?: number) => {
    if (discard()) void send({ op: 'read', slot });
  };
  const toggle = () => {
    if (saving() || !discard()) return;
    if (!open()) {
      setOpen(true);
      void send({ op: 'read' });
      return;
    }
    pending?.abort();
    pending = undefined;
    batch(() => {
      setOpen(false);
      setLoading(false);
      setSaved(undefined);
      setDraft(undefined);
      setNotice(undefined);
      setConflict(false);
    });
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
    const erased = fields.some((key) => saved()![key] && !record[key]) ||
      voices.some((voice) => saved()?.styles?.[voice] && !record.styles?.[voice]);
    if (erased && !window.confirm(t('qwenProfileErase'))) return;
    if (activate && !window.confirm(tf('qwenProfileConfirm', { slot: slotName(record.slot) }))) return;
    if (import.meta.env.MODE === 'realtime') {
      const sourceSlot = saved()!.slot;
      if (record.slot !== sourceSlot) return;
      void send({ op: 'save', ...record, sourceSlot, activate });
      return;
    }
    void send({ op: 'save', ...record, activate });
  };

  const Entry: Component<{ field: ProfileField | ProfileVoice; label: string }> = (entry) => {
    const value = () => (entry.field in profileLimits
      ? draft()?.[entry.field as ProfileField] : draft()?.styles?.[entry.field as ProfileVoice]) ?? '';
    return (
      <div class="qc-profile-entry" data-field={entry.field}>
        <TextArea rows={entry.field === 'soul' ? 3 : 2}
          label={entry.label} aria-label={entry.label} spellcheck="false"
          autocomplete="off" autocapitalize="off" value={value()}
          onInput={(event) => edit(entry.field, event.currentTarget.value)}
          hint={tf('qwenProfileBytes', { used: bytes(value()), limit: limit(entry.field) })}
          error={!valid(entry.field, value()) && t('qwenProfileInvalid')} />
        <Button class="qc-tool" aria-label={t('qwenProfileClear') + ' ' + entry.label}
          disabled={!value()} onClick={() => edit(entry.field, '')}>{t('qwenProfileClear')}</Button>
      </div>
    );
  };

  return (
    <section class="qc-panel qc-profile">
      <div class="qc-row">
        <h2>{t('qwenProfileTitle')}</h2>
        <Button class="qc-tool" aria-expanded={open()} disabled={saving() || (!open() && props.disabled)}
          onClick={toggle}>{open() ? t('qwenProfileClose') : t('qwenProfileOpen')}</Button>
      </div>
      <p class="qc-warning">{t('qwenProfilePrivacy')}</p>
      <Show when={open()}>
        <div class="qc-row">
          <strong>{saved() && tf('qwenProfileActive', { slot: slotName(saved()!.active) })}</strong>
          <Button class="qc-tool" disabled={disabled()} onClick={() => view(saved()?.slot)}>{t('qwenProfileReload')}</Button>
        </div>
        <Show when={saved()}>
          <fieldset class="qc-config" disabled={disabled()}>
            <Show when={selected()} keyed>{(voice) =>
              <div class="qc-profile-style">
                <Entry field={voice} label={tf('qwenProfileStyle', { voice })} />
                <p class="qc-note">{tf('qwenProfileStyleHint', { voice })}</p>
              </div>
            }</Show>
            <Show when={invalidStyle()}>{(voice) =>
              <p class="qc-warning">{tf('qwenProfileStyleInvalid', { voice: voice() })}</p>
            }</Show>
            <p class="qc-note">{t('qwenProfileManual')}</p>
            <div class="qc-profile-tabs">
              <For each={slots}>{(slot) =>
                <Button class="qc-tool" aria-pressed={saved()?.slot === slot} onClick={() => view(slot)}>
                  {slotName(slot)}
                </Button>
              }</For>
            </div>
            <strong>{tf('qwenProfileViewing', { slot: slotName(saved()!.slot) })}</strong>
            <Show when={saved()!.slot !== 0} fallback={<p class="qc-note">{t('qwenProfileGuestHint')}</p>}>
              <Entry field="relation" label={t('qwenProfileRelation')} />
            </Show>
            <details class="qc-profile-more">
              <summary class="qc-summary">{t('qwenProfileMore')}</summary>
              <div class="qc-profile-columns">
                <div class="qc-config">
                  <Entry field="soul" label={t('qwenProfileSoul')} />
                  <Show when={saved()!.slot !== 0}>
                  <Entry field="care" label={t('qwenProfileCare')} />
                  <p class="qc-note">{t('qwenProfileCareHint')}</p>
                  </Show>
                </div>
                <Show when={saved()!.slot !== 0}>
                <div class="qc-config">
                  <For each={memories}>{(key, i) =>
                    <Entry field={key} label={tf('qwenProfileMemory', { index: i() + 1 })} />
                  }</For>
                  <Show when={duplicate()}><p class="qc-warning">{t('qwenProfileDuplicate')}</p></Show>
                  <p class="qc-note">{t('qwenProfileRemember')}</p>
                </div>
                </Show>
              </div>
            </details>
            <p class="qc-note">{t('qwenProfileCloud')}</p>
            <div class="qc-row">
              <Button class="qc-tool" disabled={!dirty() || invalid()} onClick={() => save(false)}>
                {t('qwenProfileSave')}
              </Button>
              <Show when={saved()!.slot !== saved()!.active}>
                <Button class="qc-tool qc-profile-use" disabled={invalid()} onClick={() => save(true)}>
                  {t('qwenProfileActivate')}
                </Button>
              </Show>
            </div>
          </fieldset>
        </Show>
        <div role="status" class={notice() === 'qwenProfileSaved' ? 'qc-connected' : 'qc-warning'}>
          {loading() || saving() ? t('statusLoading') : notice() && t(notice()!)}
        </div>
      </Show>
    </section>
  );
};
