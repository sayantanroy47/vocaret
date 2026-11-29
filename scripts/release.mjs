#!/usr/bin/env node
// One version for everything: the native library, the crates and the npm
// packages are released together from one tag.
//
//   npm run release -- 1.2.0          write the version everywhere
//   npm run release -- --check 1.2.0  exit 1 unless every version is 1.2.0 (the release workflow runs this)
//   npm run release -- --notes 1.2.0  print that version's CHANGELOG.md section
//
// After setting a version: add a "## 1.2.0 (date)" section to CHANGELOG.md,
// commit, merge to main, then
//
//   git tag v1.2.0 && git push origin v1.2.0
//
// The tag starts .github/workflows/release.yml, which does the rest.
import { execSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const read = (p) => readFileSync(join(root, p), 'utf8');

/** Every place a version is written: [file, pattern with the version in group 2]. */
const PLACES = [
  ['native/CMakeLists.txt', /(project\(vocaret VERSION )([0-9.]+)/],
  ['Cargo.toml', /(\[workspace\.package\]\r?\nversion = ")([^"]+)/],
  ['Cargo.toml', /(vocaret-sys = \{ path = "crates\/vocaret-sys", version = ")([^"]+)/],
  ['Cargo.lock', /(name = "vocaret"\r?\nversion = ")([^"]+)/],
  ['Cargo.lock', /(name = "vocaret-sys"\r?\nversion = ")([^"]+)/],
  ['packages/mic-button/package.json', /("version": ")([^"]+)/],
  ['packages/composer/package.json', /("version": ")([^"]+)/],
  ['packages/node/package.json', /("version": ")([^"]+)/],
];

function versions() {
  return PLACES.map(([file, pattern]) => {
    const m = pattern.exec(read(file));
    if (!m) throw new Error(`${file}: no version found (${pattern})`);
    return { file, version: m[2] };
  });
}

function changelogSection(version) {
  const lines = read('CHANGELOG.md').split(/\r?\n/);
  const start = lines.findIndex((l) => l.startsWith(`## ${version}`));
  if (start < 0) return null;
  let end = lines.findIndex((l, i) => i > start && l.startsWith('## '));
  if (end < 0) end = lines.length;
  return lines.slice(start + 1, end).join('\n').trim();
}

const args = process.argv.slice(2);
const version = args.find((a) => !a.startsWith('--'));
if (!version || !/^\d+\.\d+\.\d+$/.test(version)) {
  console.error('usage: npm run release -- [--check | --notes] <major.minor.patch>');
  process.exit(1);
}

if (args.includes('--notes')) {
  const notes = changelogSection(version);
  if (notes === null) {
    console.error(`CHANGELOG.md has no "## ${version}" section`);
    process.exit(1);
  }
  console.log(notes);
  console.log(
    `\nThe archives are the prebuilt native library for each platform (libraries, \`vocaret.h\`, the link manifest, \`vocaret-cli\`, licences); verify a download with \`SHA256SUMS\`. No speech model is included: see [models/README.md](https://github.com/sayantanroy47/vocaret/blob/v${version}/models/README.md).`,
  );
} else if (args.includes('--check')) {
  const wrong = versions().filter((v) => v.version !== version);
  for (const v of wrong) console.error(`${v.file} says ${v.version}, expected ${version}`);
  if (changelogSection(version) === null) {
    console.error(`CHANGELOG.md has no "## ${version}" section`);
    process.exit(1);
  }
  if (wrong.length) {
    console.error(`\nRun: npm run release -- ${version}`);
    process.exit(1);
  }
  console.log(`every version is ${version}`);
} else {
  for (const [file, pattern] of PLACES) {
    const before = read(file);
    writeFileSync(join(root, file), before.replace(pattern, `$1${version}`));
  }
  // The lock file records the workspace packages' versions too.
  execSync('npm install --package-lock-only --ignore-scripts --no-audit --no-fund', { cwd: root, stdio: 'inherit' });
  console.log(`\nVersion ${version} written to:`);
  for (const file of new Set(PLACES.map(([f]) => f))) console.log(`  ${file}`);
  console.log('  package-lock.json');
  if (changelogSection(version) === null) console.log(`\nNext: add a "## ${version} (date)" section to CHANGELOG.md.`);
  console.log(`\nThen commit, merge to main, and release with:\n  git tag v${version} && git push origin v${version}`);
}
