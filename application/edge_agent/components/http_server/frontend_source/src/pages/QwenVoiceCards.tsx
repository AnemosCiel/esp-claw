import { For, type Component } from 'solid-js';
import { currentLocale, t } from '../i18n';
import './QwenVoiceCards.css';

const cards = [
  { id: 'Momo', name: '茉兔', zh: '嘴上逞强，心里惦记你', en: 'Quick wit, soft heart' },
  { id: 'Cici', name: '绵绵', zh: '温柔里藏着一点坏', en: 'Gentle with a mischievous streak' },
  { id: 'Tina', name: '甜甜', zh: '元气满满，也懂得安静', en: 'Bright, bubbly and a good listener' },
] as const;

type VoiceCardsProps = {
  voice: string;
  savedVoice: string;
  model: string;
  disabled: boolean;
  onSelect: (voice: (typeof cards)[number]['id']) => void;
};

export const QwenVoiceCards: Component<VoiceCardsProps> = (props) => {
  const zh = () => currentLocale() === 'zh-cn';
  return (
    <div class="qc-voice-cards" role="group" aria-label={t('qwenVoice')}>
      <For each={cards}>{(card, index) => {
        const selected = () => props.voice === card.id;
        const saved = () => props.savedVoice === card.id;
        const unavailable = () => card.id === 'Cici' && !props.model.startsWith('qwen3.8-');
        const status = () => {
          if (unavailable()) return zh() ? '需 Qwen 3.8' : 'Needs Qwen 3.8';
          if (saved()) return zh() ? '已保存' : 'Saved';
          if (selected()) return zh() ? '已选择' : 'Selected';
          return '';
        };
        return (
          <button type="button" class="qc-voice-card" data-voice={card.id} data-saved={String(saved())}
            aria-pressed={selected()} disabled={props.disabled || unavailable()}
            onClick={() => props.onSelect(card.id)}>
            <span class="qc-voice-number" aria-hidden="true">0{index() + 1}</span>
            <span class="qc-voice-name">
              <strong>{zh() ? card.name : card.id}</strong>
              <span>{zh() ? card.id : card.name}</span>
            </span>
            <span class="qc-voice-line">{zh() ? card.zh : card.en}</span>
            <span class="qc-voice-badge">{status()}</span>
          </button>
        );
      }}</For>
    </div>
  );
};
