import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { createServer, type Server } from 'node:http';
import type { AddressInfo } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { afterAll, beforeAll, beforeEach, describe, expect, it } from 'vitest';
import { Engine, install, installed, InstallError, splitTranscript, VERSION, type InstallProgress } from '../src/index';

// A release as GitHub serves it, on a local server: SHA256SUMS, one archive
// for this platform holding bin/vocaret-cli, and a small "model" file.
const SUFFIX = (
  {
    'win32-x64': 'windows-x64-dispatch.zip',
    'linux-x64': 'linux-x64-dispatch.tar.gz',
    'darwin-arm64': 'macos-arm64.tar.gz',
    'darwin-x64': 'macos-x64-avx2.tar.gz',
  } as Record<string, string>
)[`${process.platform}-${process.arch}`];
const EXE = process.platform === 'win32' ? 'vocaret-cli.exe' : 'vocaret-cli';
const MODEL = Buffer.from('not a real model, only bytes with a known hash');
const sha256 = (data: Buffer) => createHash('sha256').update(data).digest('hex');

const work = mkdtempSync(join(tmpdir(), 'vocaret-install-test-'));
const files = new Map<string, Buffer>();
const requests: string[] = [];
let server: Server;
let base = '';

function addRelease(version: string) {
  const tree = `vocaret-${version}-${SUFFIX.replace(/\.(zip|tar\.gz)$/, '')}`;
  const src = join(work, 'src', version);
  mkdirSync(join(src, tree, 'bin'), { recursive: true });
  writeFileSync(join(src, tree, 'bin', EXE), `engine ${version}`);
  const archive = `vocaret-${version}-${SUFFIX}`;
  const tar = process.platform === 'win32' ? join(process.env.SystemRoot ?? 'C:\\Windows', 'System32', 'tar.exe') : 'tar';
  execFileSync(tar, ['-a', '-cf', archive, tree], { cwd: src });
  const bytes = readFileSync(join(src, archive));
  files.set(`/${version}/${archive}`, bytes);
  files.set(`/${version}/SHA256SUMS`, Buffer.from(`${sha256(bytes)}  ${archive}\n${'0'.repeat(64)}  vocaret-${version}-other-platform.zip\n`));
}

const supported = SUFFIX ? describe : describe.skip;

beforeAll(async () => {
  if (!SUFFIX) return;
  addRelease('9.9.9');
  addRelease(VERSION);
  files.set('/models/tiny.bin', MODEL);
  server = createServer((req, res) => {
    requests.push(req.url ?? '');
    const body = files.get(req.url ?? '');
    if (!body) return void res.writeHead(404).end();
    res.writeHead(200, { 'Content-Length': body.length }).end(body);
  });
  await new Promise<void>((ok) => server.listen(0, '127.0.0.1', ok));
  base = `http://127.0.0.1:${(server.address() as AddressInfo).port}`;
});

afterAll(async () => {
  if (server) await new Promise((ok) => server.close(ok));
  rmSync(work, { recursive: true, force: true });
});

let dir = '';
beforeEach(() => {
  dir = mkdtempSync(join(work, 'home-'));
  requests.length = 0;
});

const model = () => ({ url: `${base}/models/tiny.bin`, sha256: sha256(MODEL) });

supported('install()', () => {
  it('downloads the engine and the model, checks both and reports progress', async () => {
    const progress: InstallProgress[] = [];
    const found = await install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: model(), onProgress: (p) => progress.push(p) });

    expect(found.dir).toBe(dir);
    expect(readFileSync(found.cli!, 'utf8')).toBe('engine 9.9.9');
    expect(readFileSync(found.model!).equals(MODEL)).toBe(true);
    expect(found.model).toBe(join(dir, 'models', 'tiny.bin'));
    expect(new Set(progress.map((p) => p.item))).toEqual(new Set(['engine', 'model']));
    expect(progress.at(-1)).toMatchObject({ item: 'model', file: 'tiny.bin', received: MODEL.length, total: MODEL.length });
    // Nothing but the two results is left behind.
    expect(readdirSync(dir).sort()).toEqual(['models', found.cli!.split(/[\\/]/).at(-3)].sort());
    expect(installed(dir)).toEqual(found);
  });

  it('makes no request when everything is already there', async () => {
    await install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: model() });
    requests.length = 0;
    const again = await install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: model() });
    expect(requests).toEqual([]);
    expect(existsSync(again.cli!)).toBe(true);
  });

  it('skips the model with model: false', async () => {
    const found = await install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: false });
    expect(found.cli).toBeTruthy();
    expect(found.model).toBeNull();
    expect(requests.some((r) => r.includes('/models/'))).toBe(false);
  });

  it('rejects a model with the wrong SHA-256 and keeps nothing of it', async () => {
    const wrong = { url: `${base}/models/tiny.bin`, sha256: 'a'.repeat(64) };
    await expect(install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: wrong })).rejects.toThrow(/SHA-256/);
    expect(readdirSync(join(dir, 'models'))).toEqual([]);
  });

  it('rejects an archive that does not match SHA256SUMS', async () => {
    const archive = `vocaret-9.9.9-${SUFFIX}`;
    files.set('/bad/SHA256SUMS', Buffer.from(`${'b'.repeat(64)}  ${archive}\n`));
    files.set(`/bad/${archive}`, files.get(`/9.9.9/${archive}`)!);
    const failed = install({ dir, version: '9.9.9', mirror: `${base}/bad`, model: false });
    await expect(failed).rejects.toBeInstanceOf(InstallError);
    await expect(failed).rejects.toThrow(/SHA256SUMS says/);
    expect(installed(dir).cli).toBeNull();
    expect(readdirSync(dir)).toEqual([]);
  });

  it('says which URL failed', async () => {
    await expect(install({ dir, version: '1.0.0', mirror: `${base}/missing`, model: false })).rejects.toThrow(
      /missing\/SHA256SUMS: HTTP 404/,
    );
  });

  it('refuses a platform without a prebuilt engine', async () => {
    await expect(install({ dir, platform: 'freebsd', arch: 'x64', model: false })).rejects.toThrow(/no prebuilt engine for freebsd-x64/);
    expect(requests).toEqual([]);
  });

  it('prefers the engine of this package version over a newer one', async () => {
    await install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: false });
    expect(installed(dir).cli).toContain('vocaret-9.9.9-');
    await install({ dir, mirror: `${base}/${VERSION}`, model: false });
    expect(installed(dir).cli).toContain(`vocaret-${VERSION}-`);
  });

  it('lets Engine find what was installed', async () => {
    await install({ dir, version: '9.9.9', mirror: `${base}/9.9.9`, model: false });
    const saved = { cli: process.env.VOCARET_CLI, model: process.env.VOCARET_MODEL };
    delete process.env.VOCARET_CLI;
    delete process.env.VOCARET_MODEL;
    try {
      // The engine is found; what is still missing is named, with the way to get it.
      await expect(new Engine({ dir }).start()).rejects.toThrow(/No model file found.*npx @vocaret\/node install/);
      await expect(new Engine({ dir: join(dir, 'empty') }).start()).rejects.toThrow(/No vocaret-cli found/);
    } finally {
      if (saved.cli !== undefined) process.env.VOCARET_CLI = saved.cli;
      if (saved.model !== undefined) process.env.VOCARET_MODEL = saved.model;
    }
  });
});

describe('splitTranscript()', () => {
  it('splits at the stable byte count, which is UTF-8', () => {
    // "Grüße " is 8 bytes: ü and ß take two each.
    expect(splitTranscript({ transcript: 'Grüße aus Köln', transcript_stable_bytes: 8 })).toEqual({ settled: 'Grüße ', live: 'aus Köln' });
  });

  it('never cuts inside a character', () => {
    expect(splitTranscript({ transcript: 'Grüße', transcript_stable_bytes: 3 })).toEqual({ settled: 'Gr', live: 'üße' });
  });

  it('copes with missing fields and counts past the end', () => {
    expect(splitTranscript({})).toEqual({ settled: '', live: '' });
    expect(splitTranscript({ transcript: 'done.', transcript_stable_bytes: 99 })).toEqual({ settled: 'done.', live: '' });
  });
});
