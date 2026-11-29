#!/usr/bin/env node
// One version for everything: the native library, the crates and the npm
// packages are released together from one tag.
//
//   npm run release -- 1.3.0          version everywhere (manifests and the docs
//                                     that quote one), changelog, commit, tag v1.3.0
//   npm run release -- 1.3.0 --push   the same, then push the branch and the tag
//
// Write the notes for the next version under "## Unreleased" in CHANGELOG.md
// as you go; the release turns that heading into "## 1.3.0 (date)". Run it on
// an up-to-date main with nothing uncommitted. The pushed tag starts
// .github/workflows/release.yml, which builds, tests and publishes.
//
// Other modes:
//   --files-only   write the version and the changelog heading, no commit or tag
//   --check        exit 1 unless every version is 1.3.0 (the release workflow runs this)
//   --notes        print that version's CHANGELOG.md section
import { execFileSync, execSync } from 'node:child_process';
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
/** Docs that quote a version in something a reader copies: a dependency line, a download URL. */
const DOCS = ['README.md', 'INTEGRATION.md', 'crates/vocaret/README.md', 'crates/vocaret-sys/README.md'];
const CHANGED = [...new Set(PLACES.map(([file]) => file)), 'package-lock.json', 'CHANGELOG.md', ...DOCS];

/** `text` with the versions it quotes set to `version`. */
function withDocVersions(text, version) {
  const minor = version.split('.').slice(0, 2).join('.');
  return text
    .replace(/(vocaret(?:-sys)? = ")\d+\.\d+(")/g, `$1${minor}$2`)
    .replace(/(releases\/download\/v)\d+\.\d+\.\d+/g, `$1${version}`)
    .replace(/(vocaret-)\d+\.\d+\.\d+(-(?:windows|linux|macos))/g, `$1${version}$2`);
}

function versions() {
  return PLACES.map(([file, pattern]) => {
    const m = pattern.exec(read(file));
    if (!m) throw new Error(`${file}: no version found (${pattern})`);
    return { file, version: m[2] };
  });
}

function changelogSection(heading) {
  const lines = read('CHANGELOG.md').split(/\r?\n/);
  const start = lines.findIndex((l) => l === `## ${heading}` || l.startsWith(`## ${heading} `));
  if (start < 0) return null;
  let end = lines.findIndex((l, i) => i > start && l.startsWith('## '));
  if (end < 0) end = lines.length;
  return lines.slice(start + 1, end).join('\n').trim();
}

const git = (...args) => execFileSync('git', args, { cwd: root, encoding: 'utf8' }).trim();
const fail = (message) => {
  console.error(message);
  process.exit(1);
};

const args = process.argv.slice(2);
const flags = new Set(args.filter((a) => a.startsWith('--')));
const version = args.find((a) => !a.startsWith('--'));
const known = ['--check', '--notes', '--files-only', '--push'];
const unknown = [...flags].filter((f) => !known.includes(f));
if (!version || !/^\d+\.\d+\.\d+$/.test(version) || unknown.length) {
  fail(`usage: npm run release -- <major.minor.patch> [--push | --files-only | --check | --notes]${unknown.length ? `\nunknown option ${unknown.join(' ')}` : ''}`);
}
const tag = `v${version}`;

if (flags.has('--notes')) {
  const notes = changelogSection(version);
  if (notes === null) fail(`CHANGELOG.md has no "## ${version}" section`);
  console.log(notes);
  console.log(
    `\nThe archives are the prebuilt native library for each platform (libraries, \`vocaret.h\`, the link manifest, \`vocaret-cli\`, licences); verify a download with \`SHA256SUMS\`. No speech model is included: see [models/README.md](https://github.com/sayantanroy47/vocaret/blob/v${version}/models/README.md).`,
  );
  process.exit(0);
}

if (flags.has('--check')) {
  const wrong = versions().filter((v) => v.version !== version);
  for (const v of wrong) console.error(`${v.file} says ${v.version}, expected ${version}`);
  if (changelogSection(version) === null) fail(`CHANGELOG.md has no "## ${version}" section`);
  if (wrong.length) fail(`\nRun: npm run release -- ${version}`);
  console.log(`every version is ${version}`);
  process.exit(0);
}

// ---- preparing a release -------------------------------------------------

const withGit = !flags.has('--files-only');
if (flags.has('--push') && !withGit) fail('--push and --files-only do not go together');

// Check everything before changing anything.
const hasNotes = changelogSection(version) !== null;
const unreleased = changelogSection('Unreleased');
if (!hasNotes && !unreleased) {
  fail(`CHANGELOG.md has nothing to release: write the notes for ${version} under a "## Unreleased" heading first.`);
}
let branch = '';
if (withGit) {
  if (git('status', '--porcelain')) fail('There are uncommitted changes. Commit or stash them first: the release commit holds the version change only.');
  branch = git('rev-parse', '--abbrev-ref', 'HEAD');
  if (branch !== 'main') fail(`You are on "${branch}". Releases are tagged on main: merge first, then run this there.`);
  if (git('tag', '--list', tag)) fail(`The tag ${tag} already exists. Pick the next version.`);
  try {
    git('fetch', '--quiet', 'origin', 'main', '--tags');
  } catch {
    fail('Could not reach origin to check that main is up to date.');
  }
  if (git('tag', '--list', tag)) fail(`The tag ${tag} already exists on origin. Pick the next version.`);
  if (git('rev-list', '--count', 'HEAD..origin/main') !== '0') fail('origin/main has commits you do not have. Pull first.');
}

for (const [file, pattern] of PLACES) {
  const before = read(file);
  writeFileSync(join(root, file), before.replace(pattern, `$1${version}`));
}
for (const file of DOCS) {
  const before = read(file);
  const after = withDocVersions(before, version);
  if (after !== before) writeFileSync(join(root, file), after);
}
if (!hasNotes) {
  const today = new Date().toISOString().slice(0, 10);
  writeFileSync(join(root, 'CHANGELOG.md'), read('CHANGELOG.md').replace(/^## Unreleased[^\r\n]*/m, `## ${version} (${today})`));
}
// The lock file records the workspace packages' versions too.
execSync('npm install --package-lock-only --ignore-scripts --no-audit --no-fund', { cwd: root, stdio: ['ignore', 'ignore', 'inherit'] });

console.log(`Version ${version} written to:`);
for (const file of CHANGED) console.log(`  ${file}`);

if (!withGit) {
  console.log(`\nNot committed (--files-only). To release: commit, then\n  git tag ${tag} && git push origin main ${tag}`);
  process.exit(0);
}

git('add', '--', ...CHANGED);
git('commit', '--quiet', '-m', `release ${version}`);
git('tag', tag);
console.log(`\nCommitted "release ${version}" and tagged ${tag}.`);

if (flags.has('--push')) {
  execFileSync('git', ['push', 'origin', 'main', tag], { cwd: root, stdio: 'inherit' });
  console.log(`\nPushed. The release workflow is running:\n  https://github.com/sayantanroy47/vocaret/actions/workflows/release.yml`);
  console.log('When it has staged the npm packages, approve them on npmjs.com (Staged Packages) or with `npm stage approve <stage-id>`.');
} else {
  console.log(`\nNothing is pushed yet. To release:\n  git push origin main ${tag}\nTo undo instead:\n  git tag -d ${tag} && git reset --hard HEAD~1`);
}
