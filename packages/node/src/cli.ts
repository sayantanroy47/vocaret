#!/usr/bin/env node
// The `vocaret` command of @vocaret/node:
//
//   npx @vocaret/node install            download the engine and a Parakeet model
//   npx @vocaret/node where              print where they are, as JSON
//   npx @vocaret/node transcribe a.wav   transcribe one file with them
import { defaultDir, install, installed, InstallError, PARAKEET_TDT_V3, VERSION, type InstallOptions } from './install';
import { EngineStartError, transcribeFile } from './index';

const USAGE = `vocaret ${VERSION}

usage:
  vocaret install [options]        download the engine for this machine and a Parakeet model
  vocaret where [--dir <path>]     print the paths of the installed engine and model, as JSON
  vocaret transcribe <file.wav> [--lang en,de] [--dir <path>]

install options:
  --dir <path>             where to put them (default: ${defaultDir()})
  --no-model               the engine only
  --model-url <url>        download this model file instead of Parakeet TDT 0.6B v3 ...
  --model-sha256 <hex>     ... and require this SHA-256 (needed with --model-url)
  --version <x.y.z|latest> engine release (default: ${VERSION})
  --platform <name>        win32, linux or darwin (default: this machine)
  --arch <name>            x64 or arm64 (default: this machine)
  --mirror <url>           directory that holds SHA256SUMS and the release archives

Without --no-model, install downloads ${PARAKEET_TDT_V3.file}
(${Math.round(PARAKEET_TDT_V3.bytes / 1e6)} MB, CC-BY-4.0 by NVIDIA: credit it in what you ship).
`;

function parse(argv: string[]): { flags: Map<string, string | true>; rest: string[] } {
  const takesValue = new Set(['dir', 'model-url', 'model-sha256', 'version', 'platform', 'arch', 'mirror', 'lang']);
  const flags = new Map<string, string | true>();
  const rest: string[] = [];
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (!a.startsWith('--')) {
      rest.push(a);
      continue;
    }
    const name = a.slice(2);
    if (takesValue.has(name)) {
      const value = argv[++i];
      if (value === undefined) throw new Error(`${a} needs a value`);
      flags.set(name, value);
    } else if (name === 'no-model' || name === 'help') {
      flags.set(name, true);
    } else {
      throw new Error(`unknown option ${a}`);
    }
  }
  return { flags, rest };
}

async function main(): Promise<number> {
  const [command, ...argv] = process.argv.slice(2);
  if (!command || command === 'help' || command === '--help' || command === '-h') {
    process.stdout.write(USAGE);
    return command ? 0 : 1;
  }
  const { flags, rest } = parse(argv);
  if (flags.has('help')) {
    process.stdout.write(USAGE);
    return 0;
  }
  const str = (name: string) => flags.get(name) as string | undefined;
  const dir = str('dir');

  if (command === 'install') {
    const options: InstallOptions = { dir, version: str('version'), mirror: str('mirror'), arch: str('arch') };
    if (str('platform')) options.platform = str('platform') as NodeJS.Platform;
    if (flags.has('no-model')) options.model = false;
    else if (str('model-url')) {
      if (!str('model-sha256')) throw new Error('--model-url needs --model-sha256');
      options.model = { url: str('model-url')!, sha256: str('model-sha256')! };
    }
    const mb = (n: number) => `${(n / 1e6).toFixed(0)} MB`;
    let current = '';
    options.onProgress = ({ item, file, received, total }) => {
      const first = file !== current;
      current = file;
      if (!process.stderr.isTTY) {
        // A log file: one line per download, not one per percent.
        if (first) process.stderr.write(`downloading ${item}: ${file}${total ? ` (${mb(total)})` : ''}\n`);
        return;
      }
      const amount = total ? `${Math.floor((received / total) * 100)}% of ${mb(total)}` : mb(received);
      process.stderr.write(`\rdownloading ${item}: ${file}  ${amount}${total && received >= total ? '\n' : ''}`);
    };
    const found = await install(options);
    process.stdout.write(`engine  ${found.cli}\nmodel   ${found.model ?? '(none)'}\n`);
    return 0;
  }

  if (command === 'where') {
    const found = installed(dir);
    process.stdout.write(`${JSON.stringify(found, null, 2)}\n`);
    return found.cli && found.model ? 0 : 1;
  }

  if (command === 'transcribe') {
    if (rest.length !== 1) throw new Error('transcribe takes one WAV file');
    const result = await transcribeFile(rest[0], { dir, languages: (str('lang') ?? 'en').split(',') });
    process.stdout.write(`${result.transcript}\n`);
    return 0;
  }

  throw new Error(`unknown command "${command}"`);
}

main().then(
  (code) => (process.exitCode = code),
  (err: Error) => {
    const expected = err instanceof InstallError || err instanceof EngineStartError;
    process.stderr.write(`vocaret: ${err.message}\n${expected ? '' : 'Run `vocaret help` for the options.\n'}`);
    process.exitCode = 1;
  },
);
