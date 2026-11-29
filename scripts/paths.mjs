// Where the playground and the setup script look for the engine binary and
// the model. First match wins.
import { existsSync, readdirSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

export const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
/** Downloads made by `npm run setup` (not tracked). */
export const localDir = join(root, '.vocaret');
export const modelsDir = join(root, 'models');

const exe = process.platform === 'win32' ? 'vocaret-cli.exe' : 'vocaret-cli';

/** The recommended model, then other Parakeet files. Whisper files load too, but only when named with VOCARET_MODEL. */
const MODEL_ORDER = [/^ggml-parakeet-ultra-q6_k\.bin$/, /^ggml-parakeet-ultra-.*\.bin$/, /^ggml-parakeet-.*\.bin$/];

/** Path to vocaret-cli, or null. `VOCARET_CLI`, a local build, an install tree, then a downloaded release. */
export function findCli() {
  const candidates = [
    process.env.VOCARET_CLI,
    join(root, 'native/build', exe),
    join(root, 'native/dist/bin', exe),
    ...downloaded().map((dir) => join(dir, 'bin', exe)),
  ];
  return candidates.find((p) => p && existsSync(p)) ?? null;
}

/** Path to a model file, or null. `VOCARET_MODEL`, then the best Parakeet file in models/. */
export function findModel() {
  if (process.env.VOCARET_MODEL) return existsSync(process.env.VOCARET_MODEL) ? process.env.VOCARET_MODEL : null;
  if (!existsSync(modelsDir)) return null;
  const files = readdirSync(modelsDir).sort();
  for (const pattern of MODEL_ORDER) {
    const hit = files.find((f) => pattern.test(f));
    if (hit) return join(modelsDir, hit);
  }
  return null;
}

/** Unpacked release archives under .vocaret/, newest version first. */
function downloaded() {
  if (!existsSync(localDir)) return [];
  const version = (name) => (/^vocaret-(\d+)\.(\d+)\.(\d+)-/.exec(name) ?? []).slice(1).map(Number);
  return readdirSync(localDir, { withFileTypes: true })
    .filter((d) => d.isDirectory() && /^vocaret-\d/.test(d.name))
    .map((d) => d.name)
    .sort((a, b) => {
      const [x, y] = [version(a), version(b)];
      return y[0] - x[0] || y[1] - x[1] || y[2] - x[2];
    })
    .map((name) => join(localDir, name));
}
