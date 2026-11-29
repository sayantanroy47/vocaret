import { dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defaultClientConditions, defineConfig } from 'vite';
import { enginePlugin } from './engine.ts';

// `npm run playground` from the repo root.
// The page talks to the native engine through the dev server (see engine.ts);
// the packages come straight from packages/*/src via their `source` export
// condition, so nothing has to be built first.
export default defineConfig({
  root: dirname(fileURLToPath(import.meta.url)),
  plugins: [enginePlugin()],
  resolve: { conditions: ['source', ...defaultClientConditions] },
  server: { port: 5181, strictPort: true },
});
