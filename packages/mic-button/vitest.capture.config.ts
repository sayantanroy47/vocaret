import { playwright } from '@vitest/browser-playwright';
import { defineConfig } from 'vitest/config';

// Visual review captures, run by hand (not in CI):
//   VITE_MIC_CAPTURE_TAG=before VITE_MIC_CAPTURE_DPR=2 npx vitest run --config vitest.capture.config.ts
// Writes PNGs to <repo>/artifacts/ui-review/mic-button/ (git-ignored).
export default defineConfig({
  test: {
    root: '.',
    include: ['test/capture/**/*.test.ts'],
    testTimeout: 60_000,
    browser: {
      enabled: true,
      headless: true,
      provider: playwright({
        launchOptions: { channel: 'chrome' },
        contextOptions: { deviceScaleFactor: Number(process.env.VITE_MIC_CAPTURE_DPR ?? 2) },
      }),
      instances: [{ browser: 'chromium', viewport: { width: 1400, height: 900 } }],
      screenshotFailures: false,
    },
  },
});
