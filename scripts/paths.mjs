// Where the playground and the setup script look for the engine binary and
// the model. First match wins.
import { existsSync, readdirSync, statSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

export const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
/** Downloads made by `npm run setup` (not tracked). */
export const localDir = join(root, '.vocaret');
/** Model files you put there yourself, and the ones `npm run setup` downloaded. */
export const modelDirs = [join(root, 'models'), join(localDir, 'models')];

const exe = process.platform === 'win32' ? 'vocaret-cli.exe' : 'vocaret-cli';

/** Parakeet first: the recommended file, other Ultra files, then any Parakeet. Whisper files come after. */
const MODEL_ORDER = [/^ggml-parakeet-ultra-q6_k\.bin$/, /^ggml-parakeet-ultra-.*\.bin$/, /^ggml-parakeet-.*\.bin$/, /\.bin$/];
/** Voice-activity models are not speech models. */
const NOT_SPEECH = /silero/i;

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

/**
 * Every speech model file found, best first: `{ name, path, bytes, parakeet }`.
 * `VOCARET_MODEL`, when set, is the only entry.
 */
export function listModels() {
  const entry = (path) => {
    const name = path.split(/[\\/]/).pop();
    return { name, path, bytes: statSync(path).size, parakeet: /parakeet/i.test(name) };
  };
  if (process.env.VOCARET_MODEL) return existsSync(process.env.VOCARET_MODEL) ? [entry(process.env.VOCARET_MODEL)] : [];
  const rank = (name) => MODEL_ORDER.findIndex((pattern) => pattern.test(name));
  const seen = new Set();
  return modelDirs
    .filter((dir) => existsSync(dir))
    .flatMap((dir) => readdirSync(dir).map((name) => ({ dir, name })))
    .filter(({ name }) => name.endsWith('.bin') && !NOT_SPEECH.test(name) && !seen.has(name) && seen.add(name))
    .sort((a, b) => rank(a.name) - rank(b.name) || a.name.localeCompare(b.name))
    .map(({ dir, name }) => entry(join(dir, name)));
}

/** Path to the model the playground starts with, or null: `VOCARET_MODEL`, then the best Parakeet file. */
export function findModel() {
  const models = listModels();
  return (models.find((m) => m.parakeet) ?? (process.env.VOCARET_MODEL ? models[0] : undefined))?.path ?? null;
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
