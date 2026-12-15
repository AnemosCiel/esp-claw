import { createSignal, onCleanup, Show } from 'solid-js';
import { t } from '../i18n';

const rate = 16000;
const maxBytes = 8 * 1024 * 1024;

// decodeAudioData resamples to the context's rate. Mix the channels before
// clipping, and write signed little-endian PCM independently of host byte order.
function wav(buffer: AudioBuffer) {
  const frames = buffer.length;
  const count = buffer.numberOfChannels;
  if (buffer.sampleRate !== rate || !Number.isInteger(frames) || !Number.isInteger(count) ||
      count < 1 || count > 8) throw new Error();
  if (frames < 1 || frames > 60 * rate) return 'qwenRecordingDuration';
  const channels = Array.from({ length: count }, (_, i) => buffer.getChannelData(i));
  const data = new DataView(new ArrayBuffer(44 + frames * 2));
  const tag = (offset: number, text: string) => {
    for (let i = 0; i < text.length; ++i) data.setUint8(offset + i, text.charCodeAt(i));
  };
  tag(0, 'RIFF');
  data.setUint32(4, data.byteLength - 8, true);
  tag(8, 'WAVEfmt ');
  data.setUint32(16, 16, true);
  data.setUint16(20, 1, true);
  data.setUint16(22, 1, true);
  data.setUint32(24, rate, true);
  data.setUint32(28, rate * 2, true);
  data.setUint16(32, 2, true);
  data.setUint16(34, 16, true);
  tag(36, 'data');
  data.setUint32(40, frames * 2, true);
  let peak = 0;
  for (let i = 0; i < frames; ++i) {
    let sum = 0;
    for (const channel of channels) sum += channel[i]!;
    if (!Number.isFinite(sum)) throw new Error();
    const sample = Math.max(-1, Math.min(1, sum / count));
    peak = Math.max(peak, Math.abs(sample));
    data.setInt16(44 + i * 2, Math.round(sample * (sample < 0 ? 32768 : 32767)), true);
  }
  if (peak < 0.001) return 'qwenRecordingSilent';
  return new Blob([data.buffer], { type: 'audio/wav' });
}

export function QwenRecording() {
  const [url, setUrl] = createSignal('');
  const [notice, setNotice] = createSignal('');
  let context: AudioContext | undefined;
  let player: HTMLAudioElement | undefined;
  let generation = 0;
  const closeContext = () => {
    if (context) void context.close().catch(() => {});
    context = undefined;
  };
  const reset = () => {
    ++generation;
    closeContext();
    if (url()) {
      player?.pause();
      player?.removeAttribute('src');
      player?.load();
      URL.revokeObjectURL(url());
      setUrl('');
    }
    setNotice('');
  };
  onCleanup(reset);

  const prepare = async (file: File) => {
    reset();
    if (!file.size || file.size > maxBytes) return setNotice(t('qwenRecordingSize'));
    const current = generation;
    setNotice(t('qwenRecordingBusy'));
    try {
      const bytes = await file.arrayBuffer();
      if (current !== generation) return;
      // Offline decoding avoids opening a playback device at a rate that
      // some phones cannot output. Only the real-time fallback needs close().
      const decoder = typeof OfflineAudioContext === 'function'
        ? new OfflineAudioContext(1, 1, rate)
        : (context = new AudioContext({ sampleRate: rate }));
      const decoded = await decoder.decodeAudioData(bytes);
      if (current !== generation) return;
      const result = wav(decoded);
      if (typeof result === 'string') return setNotice(t(result));
      setUrl(URL.createObjectURL(result));
      setNotice(t('qwenRecordingDone'));
    } catch {
      if (current === generation) setNotice(t('qwenRecordingError'));
    } finally {
      if (current === generation) closeContext();
    }
  };

  return (
    <details class="sm:col-span-2 text-sm" onToggle={(event) => {
      if (!event.currentTarget.open) reset();
    }}>
      <summary class="cursor-pointer font-medium">{t('qwenRecordingTitle')}</summary>
      <div class="space-y-3 pt-2">
        <p>{t('qwenRecordingHelp')}</p>
        <input type="file" class="max-w-full" accept="audio/*,.wav,.m4a"
          aria-label={t('qwenRecordingTitle')}
          onChange={(event) => {
            const file = event.currentTarget.files?.[0];
            event.currentTarget.value = '';
            if (file) void prepare(file);
          }}
        />
        <p role="status">{notice()}</p>
        <Show when={url()}>
          <audio ref={player} controls preload="none" class="w-full" src={url()} />
          <a class="inline-block underline" href={url()} download="reference-16k.wav">
            {t('qwenRecordingDownload')}
          </a>
        </Show>
      </div>
    </details>
  );
}
