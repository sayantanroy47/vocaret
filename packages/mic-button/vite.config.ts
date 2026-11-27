import { defineConfig } from 'vite';

// The demo imports the package straight from ./src, so no build is needed.
export default defineConfig({
  root: 'demo',
  server: { port: 5179, strictPort: true },
  preview: { port: 5179, strictPort: true },
  build: { outDir: '../demo-dist', emptyOutDir: true },
});
