import { defineConfig } from 'vitest/config';

export default defineConfig({
  // test/browser/** runs in a real browser: vitest.browser.config.ts
  test: { root: '.', include: ['test/**/*.test.ts'], exclude: ['test/browser/**'], environment: 'node' },
});
