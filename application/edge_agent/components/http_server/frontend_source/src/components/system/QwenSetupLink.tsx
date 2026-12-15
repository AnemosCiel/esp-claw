import { Show, type Component } from 'solid-js';
import { currentLocale, t } from '../../i18n';
import { appStatus } from '../../state/config';
import { Banner } from '../ui/Banner';

export const QwenSetupLink: Component = () => (
  <Show when={appStatus()?.qwen_state && window.location.protocol === 'http:'}>
    <div class="mb-4">
      <Show when={appStatus()?.qwen_https === true} fallback={<Banner kind="error" message={t('qwenHttpsDown')} />}>
        <a
          class="block rounded-[var(--radius-md)] bg-[var(--color-accent)] px-4 py-3 font-semibold text-[var(--color-text-on-accent)]"
          href={'https://' + window.location.hostname + '/?lang=' + currentLocale() + '#qwen'}
          rel="noreferrer"
        >
          {t('qwenQuickLink')} →
        </a>
        <p class="mt-2 text-sm text-[var(--color-text-secondary)]">{t('qwenVerify')}</p>
      </Show>
    </div>
  </Show>
);
