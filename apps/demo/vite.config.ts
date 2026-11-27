import { defineConfig, defaultClientConditions } from 'vite';
import react from '@vitejs/plugin-react';

// Workspace packages resolve to their TypeScript source via the "source"
// export condition, so edits in packages/* hot-reload without a build.
export default defineConfig({
  plugins: [react()],
  resolve: { conditions: ['source', ...defaultClientConditions] },
  optimizeDeps: { exclude: ['@huggingface/transformers', '@parlance/core', '@parlance/react', '@parlance/whisper'] },
  worker: { format: 'es' },
  server: { port: 5178, strictPort: true },
});
