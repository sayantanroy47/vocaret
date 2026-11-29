import { defineConfig } from 'tsup';

export default defineConfig({
  // index: the library. cli: the `vocaret` command (its shebang is kept).
  entry: { index: 'src/index.ts', cli: 'src/cli.ts' },
  format: ['esm'],
  dts: { entry: { index: 'src/index.ts' } },
  target: 'node18',
  platform: 'node',
  sourcemap: true,
  clean: true,
});
