#!/usr/bin/env node
// npm run setup: gets what the playground needs and nothing else.
//
//   1. The engine: `vocaret-cli` for this platform, from the latest GitHub
//      release (about 5 MB, checked against the release's SHA256SUMS). Skipped
//      when a local build or VOCARET_CLI already provides one.
//   2. A model: Parakeet TDT 0.6B v3 q4_k from Hugging Face (415 MB, SHA-256
//      checked). Skipped when models/ already holds a Parakeet file or
//      VOCARET_MODEL is set.
//
//   npm run setup               do both
//   npm run setup -- --check    report what is there, download nothing
//   npm run setup -- --no-model the engine only
//
// Needs Node 18+ and `tar` (part of Windows 10+, macOS and Linux).
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { createWriteStream, existsSync, mkdirSync, readFileSync, renameSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { findCli, findModel, localDir, modelsDir } from './paths.mjs';

const REPO = 'sayantanroy47/vocaret';

// Public, redistributable, and loads as it is. The recommended model for a
// product is Parakeet Ultra q6_k (more accurate, same speed); it has to be
// converted once, see models/README.md.
const MODEL = {
  file: 'ggml-parakeet-tdt-0.6b-v3-q4_k.bin',
  url: 'https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-q4_k.bin',
  bytes: 415_611_879,
  sha256: '8b205b8b39c6535e153de6fb11c51db46125d45c4f16ba496fe41a0fe71b885e',
};

const ARCHIVES = {
  'win32-x64': 'windows-x64-dispatch.zip',
  'linux-x64': 'linux-x64-dispatch.tar.gz',
  'darwin-arm64': 'macos-arm64.tar.gz',
  'darwin-x64': 'macos-x64-avx2.tar.gz',
};

const args = new Set(process.argv.slice(2));
const checkOnly = args.has('--check');
const mb = (n) => `${(n / 1e6).toFixed(0)} MB`;

async function download(url, dest, expectedBytes) {
  const res = await fetch(url, { redirect: 'follow', headers: { 'User-Agent': 'vocaret-setup' } });
  if (!res.ok || !res.body) throw new Error(`${url}: HTTP ${res.status}`);
  const total = Number(res.headers.get('content-length')) || expectedBytes || 0;
  const hash = createHash('sha256');
  const out = createWriteStream(dest);
  let done = 0;
  let shown = -1;
  for await (const chunk of res.body) {
    hash.update(chunk);
    if (!out.write(chunk)) await new Promise((r) => out.once('drain', r));
    done += chunk.length;
    const pct = total ? Math.floor((done / total) * 100) : 0;
    if (process.stdout.isTTY && pct !== shown) {
      process.stdout.write(`\r  ${pct}% of ${mb(total)}`);
      shown = pct;
    }
  }
  await new Promise((ok, fail) => out.end((e) => (e ? fail(e) : ok())));
  if (process.stdout.isTTY) process.stdout.write('\r');
  return hash.digest('hex');
}

async function getEngine() {
  const have = findCli();
  if (have) return console.log(`engine  ${have}`);
  const suffix = ARCHIVES[`${process.platform}-${process.arch}`];
  if (!suffix) {
    console.log(`engine  no prebuilt archive for ${process.platform}-${process.arch}: build native/ (see README.md)`);
    return (process.exitCode = 1);
  }
  if (checkOnly) return console.log('engine  missing: `npm run setup` downloads it');

  const api = await fetch(`https://api.github.com/repos/${REPO}/releases/latest`, {
    headers: { 'User-Agent': 'vocaret-setup', Accept: 'application/vnd.github+json' },
  });
  if (!api.ok) throw new Error(`GitHub releases: HTTP ${api.status}`);
  const release = await api.json();
  const asset = release.assets.find((a) => a.name.endsWith(`-${suffix}`));
  const sums = release.assets.find((a) => a.name === 'SHA256SUMS');
  if (!asset || !sums) throw new Error(`release ${release.tag_name} has no ${suffix} archive`);

  mkdirSync(localDir, { recursive: true });
  const archive = join(localDir, asset.name);
  console.log(`engine  downloading ${asset.name} (${mb(asset.size)}) from release ${release.tag_name}`);
  const digest = await download(asset.browser_download_url, archive, asset.size);
  const sumsPath = join(localDir, 'SHA256SUMS');
  await download(sums.browser_download_url, sumsPath);
  const expected = readFileSync(sumsPath, 'utf8')
    .split('\n')
    .map((l) => l.trim().split(/\s+/))
    .find(([, name]) => name?.replace(/^\*/, '') === asset.name)?.[0];
  if (digest !== expected) {
    rmSync(archive);
    throw new Error(`${asset.name}: SHA-256 is ${digest}, SHA256SUMS says ${expected}`);
  }
  // Windows ships bsdtar in System32, which also unpacks zip. Name it by path:
  // inside Git Bash a bare `tar` is GNU tar, which cannot.
  const tar = process.platform === 'win32' ? join(process.env.SystemRoot ?? 'C:\\Windows', 'System32', 'tar.exe') : 'tar';
  execFileSync(tar, ['-xf', asset.name], { cwd: localDir, stdio: 'inherit' });
  rmSync(archive);
  rmSync(sumsPath);
  const cli = findCli();
  if (!cli) throw new Error(`unpacked ${asset.name} but found no vocaret-cli in it`);
  console.log(`engine  ${cli}`);
}

async function getModel() {
  const have = findModel();
  if (have) return console.log(`model   ${have}`);
  if (process.env.VOCARET_MODEL) {
    console.log(`model   VOCARET_MODEL points at ${process.env.VOCARET_MODEL}, which does not exist`);
    return (process.exitCode = 1);
  }
  if (checkOnly || args.has('--no-model')) {
    return console.log(`model   missing: \`npm run setup\` downloads ${MODEL.file} (${mb(MODEL.bytes)})`);
  }
  mkdirSync(modelsDir, { recursive: true });
  const dest = join(modelsDir, MODEL.file);
  const part = `${dest}.part`;
  console.log(`model   downloading ${MODEL.file} (${mb(MODEL.bytes)}) from Hugging Face`);
  const digest = await download(MODEL.url, part, MODEL.bytes);
  if (digest !== MODEL.sha256) {
    rmSync(part);
    throw new Error(`${MODEL.file}: SHA-256 is ${digest}, expected ${MODEL.sha256}`);
  }
  renameSync(part, dest);
  console.log(`model   ${dest}`);
  console.log('        Parakeet TDT 0.6B v3 by NVIDIA, CC-BY-4.0. Credit it in anything you ship.');
}

try {
  await getEngine();
  await getModel();
  if (!process.exitCode && findCli() && findModel()) console.log('\nReady. Start the playground with: npm run playground');
} catch (err) {
  console.error(`\nsetup failed: ${err.message}`);
  process.exitCode = 1;
}
