// Getting the engine and a model onto the machine.
//
// `install()` downloads the prebuilt `vocaret-cli` for a platform from the
// GitHub release that matches this package's version, and a Parakeet model,
// checks both against their SHA-256 and unpacks them into one directory.
// `installed()` reports what is there without touching the network; `Engine`
// uses it when no `cli` or `model` is given.
import { execFile } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createWriteStream, existsSync, mkdirSync, readdirSync, readFileSync, renameSync, rmSync } from 'node:fs';
import { homedir } from 'node:os';
import { basename, join } from 'node:path';

const REPO = 'sayantanroy47/vocaret';

/** This package's version: the release `install()` takes the engine from. */
export const VERSION: string = (
  JSON.parse(readFileSync(new URL('../package.json', import.meta.url), 'utf8')) as { version: string }
).version;

/** A model file to download: where it is, and the SHA-256 it must have. */
export interface ModelSource {
  url: string;
  /** Lower-case hex. A download with another hash is deleted and `install()` rejects. */
  sha256: string;
  /** File name to store it under. Default: the last segment of `url`. */
  file?: string;
  /** Size in bytes, for progress when the server sends no Content-Length. */
  bytes?: number;
}

/**
 * NVIDIA Parakeet TDT 0.6B v3, quantised to q4_k: the public Parakeet file
 * the engine loads as it is (415 MB, CC-BY-4.0: credit NVIDIA in what you ship).
 */
export const PARAKEET_TDT_V3: Readonly<Required<ModelSource>> = Object.freeze({
  url: 'https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-q4_k.bin',
  sha256: '8b205b8b39c6535e153de6fb11c51db46125d45c4f16ba496fe41a0fe71b885e',
  file: 'ggml-parakeet-tdt-0.6b-v3-q4_k.bin',
  bytes: 415_611_879,
});

export interface InstallProgress {
  item: 'engine' | 'model';
  file: string;
  received: number;
  /** 0 when the size is not known. */
  total: number;
}

export interface InstallOptions {
  /** Where to put everything. Default: `defaultDir()`. */
  dir?: string;
  /** Release to take the engine from: `'1.2.0'` or `'latest'`. Default: this package's version. */
  version?: string;
  /** `false` to leave the engine alone and fetch the model only. Default true. */
  engine?: boolean;
  /**
   * The model to download. Default `PARAKEET_TDT_V3`. Pass your own
   * `{ url, sha256 }` to fetch the file your product ships from your own
   * store, or `false` for the engine only.
   */
  model?: ModelSource | false;
  /** Target platform, to fetch the engine for a machine other than this one. Default `process.platform`. */
  platform?: NodeJS.Platform;
  /** Target architecture: `'x64'` or `'arm64'`. Default `process.arch`. */
  arch?: string;
  /**
   * URL of a directory that holds the release's files (`SHA256SUMS` and the
   * archives), for a mirror in your own artifact store. Default: the GitHub
   * release.
   */
  mirror?: string;
  /** Called as bytes arrive, at most once per percent. */
  onProgress?: (progress: InstallProgress) => void;
}

export interface Installed {
  /** The directory that was searched or filled. */
  dir: string;
  /** Path to `vocaret-cli`, or null when it is not there. */
  cli: string | null;
  /** Path to a model file, or null when there is none. */
  model: string | null;
}

/** Thrown by `install()`; `message` says which download failed and why. */
export class InstallError extends Error {
  constructor(message: string) {
    super(message);
    this.name = 'InstallError';
  }
}

/**
 * The per-user directory `install()` fills when no `dir` is given:
 * `VOCARET_HOME` when set, otherwise `%LOCALAPPDATA%\vocaret` on Windows,
 * `~/Library/Caches/vocaret` on macOS and `$XDG_CACHE_HOME/vocaret` (or
 * `~/.cache/vocaret`) elsewhere.
 */
export function defaultDir(): string {
  if (process.env.VOCARET_HOME) return process.env.VOCARET_HOME;
  if (process.platform === 'win32') return join(process.env.LOCALAPPDATA ?? join(homedir(), 'AppData', 'Local'), 'vocaret');
  if (process.platform === 'darwin') return join(homedir(), 'Library', 'Caches', 'vocaret');
  return join(process.env.XDG_CACHE_HOME ?? join(homedir(), '.cache'), 'vocaret');
}

/** Release archive for a platform, without the `vocaret-<version>-` prefix. */
function archiveSuffix(platform: string, arch: string): string {
  const suffix = (
    {
      'win32-x64': 'windows-x64-dispatch.zip',
      'linux-x64': 'linux-x64-dispatch.tar.gz',
      'darwin-arm64': 'macos-arm64.tar.gz',
      'darwin-x64': 'macos-x64-avx2.tar.gz',
    } as Record<string, string>
  )[`${platform}-${arch}`];
  if (!suffix) {
    throw new InstallError(
      `There is no prebuilt engine for ${platform}-${arch}. Build native/ from source (https://github.com/${REPO}#building-from-source) and pass its vocaret-cli as \`cli\`.`,
    );
  }
  return suffix;
}

const exeName = (platform: string) => (platform === 'win32' ? 'vocaret-cli.exe' : 'vocaret-cli');
const versionOf = (name: string) => (/^vocaret-(\d+)\.(\d+)\.(\d+)-/.exec(name) ?? []).slice(1).map(Number);

/** Best model file in a directory: the recommended Parakeet, another Parakeet, then anything. */
function pickModel(dir: string): string | null {
  if (!existsSync(dir)) return null;
  const files = readdirSync(dir)
    .filter((f) => f.endsWith('.bin'))
    .sort();
  const order = [/^ggml-parakeet-ultra-q6_k\.bin$/, /^ggml-parakeet-ultra-/, /^ggml-parakeet-/, /./];
  for (const pattern of order) {
    const hit = files.find((f) => pattern.test(f));
    if (hit) return join(dir, hit);
  }
  return null;
}

/**
 * What `install()` has put in `dir` (default `defaultDir()`), without any
 * network access. With several engine versions there, the one matching this
 * package wins, then the newest.
 */
export function installed(dir: string = defaultDir(), platform: string = process.platform, arch: string = process.arch): Installed {
  const found: Installed = { dir, cli: null, model: pickModel(join(dir, 'models')) };
  if (!existsSync(dir)) return found;
  let suffix: string;
  try {
    suffix = archiveSuffix(platform, arch).replace(/\.(zip|tar\.gz)$/, '');
  } catch {
    return found;
  }
  const rank = (name: string) => (name.startsWith(`vocaret-${VERSION}-`) ? 1 : 0);
  const trees = readdirSync(dir, { withFileTypes: true })
    .filter((d) => d.isDirectory() && d.name.endsWith(`-${suffix}`) && versionOf(d.name).length === 3)
    .map((d) => d.name)
    .sort((a, b) => {
      const [x, y] = [versionOf(a), versionOf(b)];
      return rank(b) - rank(a) || y[0] - x[0] || y[1] - x[1] || y[2] - x[2];
    });
  for (const tree of trees) {
    const cli = join(dir, tree, 'bin', exeName(platform));
    if (existsSync(cli)) {
      found.cli = cli;
      break;
    }
  }
  return found;
}

async function download(
  url: string,
  dest: string,
  report: ((received: number, total: number) => void) | null,
  expectedBytes = 0,
): Promise<string> {
  let res: Response;
  try {
    res = await fetch(url, { redirect: 'follow', headers: { 'User-Agent': 'vocaret-install' } });
  } catch (err) {
    throw new InstallError(`Could not reach ${url}: ${(err as Error).message}`);
  }
  if (!res.ok || !res.body) throw new InstallError(`${url}: HTTP ${res.status}`);
  const total = Number(res.headers.get('content-length')) || expectedBytes;
  const hash = createHash('sha256');
  const out = createWriteStream(dest);
  const failed = new Promise<never>((_, fail) => out.once('error', fail));
  let received = 0;
  let shown = -1;
  try {
    for await (const chunk of res.body as unknown as AsyncIterable<Uint8Array>) {
      hash.update(chunk);
      if (!out.write(chunk)) await Promise.race([new Promise<void>((ok) => out.once('drain', () => ok())), failed]);
      received += chunk.length;
      const percent = total ? Math.floor((received / total) * 100) : -1;
      if (report && (percent !== shown || !total)) {
        shown = percent;
        report(received, total);
      }
    }
    await Promise.race([new Promise<void>((ok) => out.end(() => ok())), failed]);
  } catch (err) {
    out.destroy();
    rmSync(dest, { force: true });
    throw err instanceof InstallError ? err : new InstallError(`${url}: ${(err as Error).message}`);
  }
  return hash.digest('hex');
}

function unpack(archive: string, into: string): Promise<void> {
  // Windows ships bsdtar in System32, which also reads zip. Named by path:
  // in Git Bash a bare `tar` is GNU tar, which does not.
  const zip = archive.endsWith('.zip');
  const [cmd, args] =
    process.platform === 'win32'
      ? [join(process.env.SystemRoot ?? 'C:\\Windows', 'System32', 'tar.exe'), ['-xf', archive, '-C', into]]
      : zip
        ? ['unzip', ['-q', archive, '-d', into]]
        : ['tar', ['-xzf', archive, '-C', into]];
  return new Promise((ok, fail) => {
    execFile(cmd, args, { windowsHide: true }, (err, _out, stderr) => {
      if (err) fail(new InstallError(`Could not unpack ${basename(archive)} with ${cmd}: ${String(stderr).trim() || err.message}`));
      else ok();
    });
  });
}

async function installEngine(o: InstallOptions, dir: string, platform: string, arch: string): Promise<void> {
  const suffix = archiveSuffix(platform, arch);
  const version = o.version ?? VERSION;
  const tag = version === 'latest' ? 'latest/download' : `download/v${version}`;
  const base = (o.mirror ?? `https://github.com/${REPO}/releases/${tag}`).replace(/\/+$/, '');

  const work = join(dir, `.download-${process.pid}-${Date.now()}`);
  mkdirSync(work, { recursive: true });
  try {
    // The checksum list names the archive, which also tells us the version of "latest".
    const sumsPath = join(work, 'SHA256SUMS');
    await download(`${base}/SHA256SUMS`, sumsPath, null);
    const sums = readFileSync(sumsPath, 'utf8')
      .split('\n')
      .map((line) => line.trim().split(/\s+/))
      .filter((parts) => parts.length === 2)
      .map(([sha256, name]) => ({ sha256: sha256.toLowerCase(), name: name.replace(/^\*/, '') }));
    const entry = sums.find((s) => s.name.endsWith(`-${suffix}`) && versionOf(s.name).length === 3);
    if (!entry) throw new InstallError(`${base}/SHA256SUMS lists no ${suffix} archive`);
    const tree = entry.name.replace(/\.(zip|tar\.gz)$/, '');
    if (existsSync(join(dir, tree, 'bin', exeName(platform)))) return; // "latest" is what we already have

    const archive = join(work, entry.name);
    const digest = await download(`${base}/${entry.name}`, archive, (received, total) =>
      o.onProgress?.({ item: 'engine', file: entry.name, received, total }),
    );
    if (digest !== entry.sha256) {
      throw new InstallError(`${entry.name}: SHA-256 is ${digest}, but SHA256SUMS says ${entry.sha256}`);
    }
    await unpack(archive, work);
    if (!existsSync(join(work, tree, 'bin', exeName(platform)))) {
      throw new InstallError(`${entry.name} has no bin/${exeName(platform)}`);
    }
    try {
      renameSync(join(work, tree), join(dir, tree));
    } catch (err) {
      // Another install finished first: its copy is the same archive.
      if (!existsSync(join(dir, tree, 'bin', exeName(platform)))) throw err;
    }
  } finally {
    rmSync(work, { recursive: true, force: true });
  }
}

async function installModel(source: ModelSource, dir: string, onProgress: InstallOptions['onProgress']): Promise<string> {
  const file = source.file ?? basename(new URL(source.url).pathname);
  if (!file || /[\\/]/.test(file)) throw new InstallError(`"${file}" is not a file name; pass \`file\` with the model source`);
  if (!/^[0-9a-f]{64}$/i.test(source.sha256)) throw new InstallError(`${file}: \`sha256\` must be 64 hex digits`);
  const models = join(dir, 'models');
  const dest = join(models, file);
  if (existsSync(dest)) return dest;
  mkdirSync(models, { recursive: true });
  const part = `${dest}.${process.pid}.part`;
  const digest = await download(
    source.url,
    part,
    (received, total) => onProgress?.({ item: 'model', file, received, total }),
    source.bytes,
  );
  if (digest !== source.sha256.toLowerCase()) {
    rmSync(part, { force: true });
    throw new InstallError(`${file}: SHA-256 is ${digest}, expected ${source.sha256.toLowerCase()}`);
  }
  renameSync(part, dest);
  return dest;
}

/**
 * Downloads what is missing and resolves with the paths. What is already in
 * `dir` is kept, so calling this at every application start costs nothing
 * after the first time.
 *
 * ```ts
 * const { cli, model } = await install();           // engine + Parakeet, about 420 MB once
 * const engine = new Engine({ cli, model });
 * ```
 */
export async function install(options: InstallOptions = {}): Promise<Installed> {
  const dir = options.dir ?? defaultDir();
  const platform = options.platform ?? process.platform;
  const arch = options.arch ?? process.arch;
  mkdirSync(dir, { recursive: true });

  // An exact version that is already unpacked needs no request at all.
  const version = options.version ?? VERSION;
  const tree = `vocaret-${version}-${archiveSuffix(platform, arch).replace(/\.(zip|tar\.gz)$/, '')}`;
  const wantEngine = options.engine !== false;
  if (wantEngine && (version === 'latest' || !existsSync(join(dir, tree, 'bin', exeName(platform))))) {
    await installEngine(options, dir, platform, arch);
  }

  const result = installed(dir, platform, arch);
  if (wantEngine && version !== 'latest') result.cli = join(dir, tree, 'bin', exeName(platform));
  if (options.model !== false) result.model = await installModel(options.model ?? PARAKEET_TDT_V3, dir, options.onProgress);
  return result;
}
