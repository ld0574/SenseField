import { defineConfig } from 'vite';

export default defineConfig({
  base: '/SenseField/',
  build: {
    target: 'es2022',
    rollupOptions: {
      input: {
        main: new URL('./index.html', import.meta.url).pathname,
        impact: new URL('./impact.html', import.meta.url).pathname,
      },
      output: {
        manualChunks: {
          'field-renderer': ['three'],
        },
      },
    },
  },
});
