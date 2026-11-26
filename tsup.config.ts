import { defineConfig } from 'tsup';

export default defineConfig({
  entry: {
    index: 'src/index.ts',
    'react/index': 'src/react/index.ts',
    'whisper/index': 'src/whisper/index.ts',
    'whisper/worker': 'src/whisper/worker.ts',
  },
  format: ['esm'],
  dts: { entry: { index: 'src/index.ts', 'react/index': 'src/react/index.ts', 'whisper/index': 'src/whisper/index.ts' } },
  target: 'es2022',
  splitting: true,
  sourcemap: true,
  clean: true,
  treeshake: true,
  external: ['react', 'react-dom', 'react/jsx-runtime', '@huggingface/transformers'],
});
