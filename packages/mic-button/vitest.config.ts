import { defineConfig } from 'vitest/config';

// Own config so the tests do not inherit the demo's vite root (demo/).
export default defineConfig({
  test: {
    root: '.',
    include: ['test/**/*.test.ts'],
    environment: 'node',
  },
});
