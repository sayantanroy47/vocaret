import { dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defaultClientConditions, defineConfig } from 'vite';
import { enginePlugin } from './engine.ts';

// `npm run demo` from the repo root (or `npx vite --config apps/demo/vite.config.ts`).
// The page talks to the native engine through the dev server (see engine.ts);
// the mic button comes straight from packages/mic-button/src via its `source`
// export condition.
export default defineConfig({
  root: dirname(fileURLToPath(import.meta.url)),
  plugins: [enginePlugin()],
  resolve: { conditions: ['source', ...defaultClientConditions] },
  server: { port: 5181, strictPort: true },
});
