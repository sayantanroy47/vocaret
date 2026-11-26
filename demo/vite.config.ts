import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import { fileURLToPath } from 'node:url';

const dist = (p: string) => fileURLToPath(new URL(`../dist/${p}`, import.meta.url));

// The demo consumes the *built* package, exactly as a host app would.
export default defineConfig({
  root: fileURLToPath(new URL('.', import.meta.url)),
  plugins: [react()],
  resolve: {
    alias: [
      { find: /^parlance\/react$/, replacement: dist('react/index.js') },
      { find: /^parlance\/whisper$/, replacement: dist('whisper/index.js') },
      { find: /^parlance$/, replacement: dist('index.js') },
    ],
  },
  optimizeDeps: { exclude: ['@huggingface/transformers'] },
  worker: { format: 'es' },
  server: { port: 5178, strictPort: true },
});
