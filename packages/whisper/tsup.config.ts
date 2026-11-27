import { readFile, writeFile } from 'node:fs/promises';
import { defineConfig } from 'tsup';

export default defineConfig({
  entry: { index: 'src/index.ts', worker: 'src/worker.ts' },
  format: ['esm'],
  dts: { entry: { index: 'src/index.ts' } },
  target: 'es2022',
  sourcemap: true,
  clean: true,
  treeshake: true,
  external: ['@huggingface/transformers', '@parlance/core'],
  // Source points at ./worker.ts (so Vite can serve it in dev); the build ships worker.js.
  async onSuccess() {
    const file = 'dist/index.js';
    const js = await readFile(file, 'utf8');
    const out = js.replace(/new URL\((["'])\.\/worker\.ts\1/g, 'new URL($1./worker.js$1');
    if (out === js) throw new Error('worker URL rewrite did not match');
    await writeFile(file, out);
  },
});
