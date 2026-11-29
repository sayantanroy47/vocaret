#!/usr/bin/env node
// npm run setup: gets what the playground needs and nothing else, with the
// same `install()` that @vocaret/node gives an application.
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
// Downloads go to .vocaret/ in the repository (not tracked). Needs Node 18+
// and `tar` (part of Windows 10+, macOS and Linux).
import { execSync } from 'node:child_process';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { findCli, findModel, localDir, root } from './paths.mjs';

const args = new Set(process.argv.slice(2));
const checkOnly = args.has('--check');
const mb = (n) => `${(n / 1e6).toFixed(0)} MB`;

/** The package's install(), from its build (made here: it takes a second). */
async function loadInstall() {
  execSync('npm run build -w @vocaret/node --silent', { cwd: root, stdio: ['ignore', 'ignore', 'inherit'] });
  return import(pathToFileURL(join(root, 'packages/node/dist/index.js')).href);
}

const onProgress = ({ file, received, total }) => {
  if (!process.stdout.isTTY || !total) return;
  process.stdout.write(`\r  ${file}  ${Math.floor((received / total) * 100)}% of ${mb(total)}${received >= total ? '\n' : ''}`);
};

try {
  let cli = findCli();
  let model = findModel();
  const wantModel = !model && !args.has('--no-model') && !process.env.VOCARET_MODEL;

  if (!checkOnly && (!cli || wantModel)) {
    const { install, PARAKEET_TDT_V3 } = await loadInstall();
    if (!cli) console.log('engine  downloading the latest release');
    if (wantModel) console.log(`model   downloading ${PARAKEET_TDT_V3.file} (${mb(PARAKEET_TDT_V3.bytes)}) from Hugging Face`);
    // "latest": the version in this checkout may not be released yet.
    await install({ dir: localDir, version: 'latest', engine: !cli, model: wantModel ? PARAKEET_TDT_V3 : false, onProgress });
    cli = findCli();
    model = findModel();
    if (wantModel) console.log('        Parakeet TDT 0.6B v3 by NVIDIA, CC-BY-4.0. Credit it in anything you ship.');
  }

  console.log(`engine  ${cli ?? 'missing: `npm run setup` downloads it'}`);
  if (model) console.log(`model   ${model}`);
  else if (process.env.VOCARET_MODEL) console.log(`model   VOCARET_MODEL points at ${process.env.VOCARET_MODEL}, which does not exist`);
  else console.log('model   missing: `npm run setup` downloads Parakeet TDT 0.6B v3 (415 MB)');

  if (cli && model) console.log('\nReady. Start the playground with: npm run playground');
  else if (!cli || process.env.VOCARET_MODEL) process.exitCode = 1;
} catch (err) {
  console.error(`\nsetup failed: ${err.message}`);
  process.exitCode = 1;
}
