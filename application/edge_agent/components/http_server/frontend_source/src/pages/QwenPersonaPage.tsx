import { type Component } from 'solid-js';
import type { ProfileVoice } from '../api/client';
import { Button } from '../components/ui/Button';
import { t, tf } from '../i18n';
import { QwenProfileCard } from './QwenProfileCard';
import { QwenVoiceCards } from './QwenVoiceCards';

export const QwenPersonaPage: Component<{
  voice: string;
  savedVoice: string;
  disabled: boolean;
  changed: boolean;
  onSelect: (voice: ProfileVoice) => void;
  onTransfer: () => void;
  onDirty: (dirty: boolean) => void;
  onSaving: (saving: boolean) => void;
}> = (props) => (
  <>
    <p>{t('qwenProfileVoices')}</p>
    <QwenVoiceCards voice={props.voice} savedVoice={props.savedVoice}
      disabled={props.disabled} onSelect={props.onSelect} />
    <div class="qc-row qc-persona-actions">
      <div aria-live="polite">
        <strong>{props.savedVoice === props.voice
          ? tf('qwenPersonaSaved', { saved: props.savedVoice })
          : tf('qwenPersonaSelection', { saved: props.savedVoice, selected: props.voice })}</strong>
        <p class="qc-note">
          {t('qwenPersonaHint')}
        </p>
      </div>
      <Button class="qc-persona-apply" disabled={props.disabled || !props.changed}
        onClick={props.onTransfer}>{t('qwenPersonaTransfer')}</Button>
    </div>
    <QwenProfileCard voice={props.voice} disabled={props.disabled}
      onDirty={props.onDirty} onSaving={props.onSaving} />
  </>
);
