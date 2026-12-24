import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';
import solidPlugin from 'vite-plugin-solid';
import tailwindcss from '@tailwindcss/vite';
import { viteSingleFile } from 'vite-plugin-singlefile';
import { compression } from 'vite-plugin-compression2';

export default defineConfig(({ mode }) => ({
  resolve: {
    alias: mode === 'realtime'
      ? [{ find: /^\.\/App$/, replacement: fileURLToPath(new URL('./src/RealtimeApp.tsx', import.meta.url)) }]
      : [],
  },
  plugins: [
    solidPlugin(),
    tailwindcss(),
    viteSingleFile({ removeViteModuleLoader: true }),
    compression({ algorithms: ['gzip'] }),
  ],
  server: {
    port: 3000,
    proxy: {
      '/api': 'http://esp-claw.local/',
      '/files': 'http://esp-claw.local/',
    },
  },
  build: {
    target: 'es2020',
    outDir: mode === 'realtime' ? 'dist-realtime' : 'dist',
    emptyOutDir: true,
    cssCodeSplit: false,
    assetsInlineLimit: 100_000_000,
    chunkSizeWarningLimit: 4_000,
    rollupOptions: {
      // The dedicated panel only exports helpers and a component. Discard its
      // module initializer as well as its body when the compat build omits it.
      treeshake: {
        moduleSideEffects: (id) => id.endsWith('/QwenLiveSettings.tsx') ? false : undefined,
      },
      output: {
        codeSplitting: false,
      },
    },
  },
}));
