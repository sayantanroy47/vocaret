import { defineConfig } from 'tsup';

export default defineConfig({
  entry: { index: 'src/index.ts' },
  format: ['esm'],
  dts: true,
  target: 'node18',
  platform: 'node',
  sourcemap: true,
  clean: true,
});
