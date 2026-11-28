import { playwright } from '@vitest/browser-playwright';
import { defineConfig } from 'vitest/config';

// Real-browser tests (`npm run test:browser`): Chrome through Playwright,
// headless. They cover what jsdom cannot: canvas pixels, layout, focus,
// pointer and keyboard input. `channel: 'chrome'` uses the installed Chrome,
// so no browser download is needed locally or on the CI runners.
export default defineConfig({
  test: {
    root: '.',
    include: ['test/browser/**/*.test.ts'],
    browser: {
      enabled: true,
      headless: true,
      provider: playwright({ launchOptions: { channel: 'chrome' } }),
      instances: [{ browser: 'chromium' }],
      screenshotFailures: false,
    },
  },
});
