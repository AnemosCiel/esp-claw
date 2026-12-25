import { For, type Component } from 'solid-js';
import { currentLocale, t } from '../../i18n';

const cards = [
  {
    id: 'Momo',
    num: '01',
    en: 'MOMO',
    name: '茉兔',
    roleZh: 'VOICE 01 · 温柔贴心',
    roleEn: 'VOICE 01 · Warm & Gentle',
    zh: '声线柔和自然，适合日常陪聊与长对话交互。',
    enDesc: 'Warm natural tone suited for daily chats and long dialogues.',
    chipZh: '打断音：你说',
    chipEn: 'Cue: 你说',
  },
  {
    id: 'Cici',
    num: '02',
    en: 'CICI',
    name: '绵绵',
    roleZh: 'VOICE 02 · 轻快俏皮',
    roleEn: 'VOICE 02 · Playful & Crisp',
    zh: '语调清脆灵动，适合轻松闲聊与即时问答。',
    enDesc: 'Crisp and nimble cadence for quick Q&A and banter.',
    chipZh: '打断音：你说',
    chipEn: 'Cue: 你说',
  },
  {
    id: 'Tina',
    num: '03',
    en: 'TINA',
    name: '甜甜',
    roleZh: 'VOICE 03 · 元气明朗',
    roleEn: 'VOICE 03 · Bright & Clear',
    zh: '表达干脆利落，适合早间播报与快速指令。',
    enDesc: 'Bright, direct articulation for briefings and commands.',
    chipZh: '打断音：你说',
    chipEn: 'Cue: 你说',
  },
] as const;

export type OperatorVoiceId = (typeof cards)[number]['id'];

type VoiceCardsProps = {
  voice: string;
  savedVoice: string;
  customActive?: boolean;
  disabled: boolean;
  onSelect: (voice: OperatorVoiceId) => void;
};

// Pure-CSS Arknights operator cards (zero img/svg/canvas inside .qc-voice-card).
export const RhodesVoiceCards: Component<VoiceCardsProps> = (props) => {
  const zh = () => currentLocale() === 'zh-cn';
  return (
    <div
      class="qc-voice-cards rh-voice-cards"
      classList={{ 'rh-voice-cards-style-only': !!props.customActive }}
      role="group"
      aria-label={t('qwenVoice')}
    >
      <For each={cards}>
        {(card) => {
          const selected = () => props.voice === card.id;
          const saved = () => props.savedVoice === card.id;
          const status = () => {
            if (props.customActive) {
              if (selected() && saved()) return zh() ? '当前语气基底' : 'Active style';
              if (selected()) return zh() ? '待保存语气' : 'Style draft';
              if (saved()) return zh() ? '已保存语气' : 'Saved style';
              return '';
            }
            if (selected() && saved()) return zh() ? '当前发声' : 'Active voice';
            if (selected()) return zh() ? '待保存发声' : 'Selected';
            if (saved()) return zh() ? '已保存' : 'Saved';
            return '';
          };
          return (
            <button
              type="button"
              class="qc-voice-card rh-op-card"
              data-voice={card.id}
              data-saved={String(saved())}
              aria-pressed={selected()}
              disabled={props.disabled}
              onClick={() => props.onSelect(card.id)}
            >
              <span class="qc-voice-number rh-op-watermark" aria-hidden="true">
                {card.num}
              </span>
              <span class="rh-op-top">
                <span class="rh-op-role">{zh() ? card.roleZh : card.roleEn}</span>
                <span class="qc-voice-badge rh-op-badge">{status()}</span>
              </span>
              <span class="qc-voice-name rh-op-title">
                <span class="rh-op-en">{card.en}</span>
                <strong>{zh() ? card.name : card.id}</strong>
              </span>
              <span class="rh-op-rule" aria-hidden="true" />
              <span class="qc-voice-line rh-op-desc">{zh() ? card.zh : card.enDesc}</span>
              <span class="rh-op-tags" aria-hidden="true">
                <span class="rh-op-tag rh-op-tag-accent">
                  {props.customActive
                    ? zh()
                      ? '仅作语气风格'
                      : 'Style base only'
                    : zh()
                      ? card.chipZh
                      : card.chipEn}
                </span>
              </span>
            </button>
          );
        }}
      </For>
    </div>
  );
};
