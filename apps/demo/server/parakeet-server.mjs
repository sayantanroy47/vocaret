// Local speech endpoint for the demo: runs the native Parakeet Ultra engine
// (parlance-cli) on each utterance the browser sends. No dependencies.
//
//   node apps/demo/server/parakeet-server.mjs
//
// The browser sends, per utterance (multipart/form-data, see httpEngine):
//   audio    16 kHz mono WAV
//   hints    JSON array of vocabulary terms (the "harness context")
//   context  draft text before the caret
// Hints are passed to the engine's vocabulary biasing (--vocab-file), so
// "Postgres" is favoured while decoding instead of only being patched after.
//
// Env overrides:
//   PARLANCE_CLI    path to parlance-cli executable
//   PARLANCE_MODEL  path to ggml-parakeet-ultra-q6_k.bin
//   PARLANCE_BOOST  vocabulary boost (0 = engine default)
//   PORT            default 5180

import { createServer } from 'node:http';
import { spawn } from 'node:child_process';
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, '../../..');
const CLI = process.env.PARLANCE_CLI ?? join(root, 'native/build/parlance-cli.exe');
const MODEL = process.env.PARLANCE_MODEL ?? join(root, 'models/ggml-parakeet-ultra-q6_k.bin');
const BOOST = process.env.PARLANCE_BOOST;
const PORT = Number(process.env.PORT ?? 5180);

const WORD_REMOVED = 0x4;

const cors = {
  'Access-Control-Allow-Origin': '*',
  'Access-Control-Allow-Methods': 'POST, OPTIONS',
  'Access-Control-Allow-Headers': '*',
};

function runCli(args) {
  return new Promise((resolveP, reject) => {
    const p = spawn(CLI, args, { windowsHide: true });
    let out = '';
    let err = '';
    p.stdout.on('data', (d) => (out += d));
    p.stderr.on('data', (d) => (err += d));
    p.on('error', reject);
    p.on('close', (code) => {
      if (code !== 0) return reject(new Error(`parlance-cli exited ${code}: ${err.trim()}`));
      const lines = out
        .split('\n')
        .filter((l) => l.startsWith('{'))
        .map((l) => JSON.parse(l));
      const summary = lines.find((o) => o.type === 'summary');
      if (!summary) return reject(new Error('no summary from parlance-cli'));
      // The engine's own VAD may split one browser utterance into several finals.
      const words = lines
        .filter((o) => o.type === 'event' && o.kind === 'final' && Array.isArray(o.words))
        .flatMap((o) => o.words)
        .filter((w) => !(w.flags & WORD_REMOVED))
        .map((w) => ({
          text: w.text,
          confidence: w.confidence,
          start: w.start_ms / 1000,
          end: w.end_ms / 1000,
        }));
      resolveP({ summary, words });
    });
  });
}

const server = createServer(async (req, res) => {
  if (req.method === 'OPTIONS') {
    res.writeHead(204, cors).end();
    return;
  }
  if (req.method !== 'POST' || !req.url?.startsWith('/transcribe')) {
    res.writeHead(404, cors).end('not found');
    return;
  }
  let dir;
  try {
    // Parse multipart/form-data with the built-in fetch Request API.
    const form = await new Request('http://local/', {
      method: 'POST',
      headers: req.headers,
      body: req,
      duplex: 'half',
    }).formData();
    const audio = form.get('audio');
    if (!audio || typeof audio === 'string') throw new Error('missing audio');
    let hints = [];
    try {
      hints = JSON.parse(String(form.get('hints') ?? '[]')).map(String).filter(Boolean);
    } catch {}
    const context = String(form.get('context') ?? '').slice(-400);

    dir = await mkdtemp(join(tmpdir(), 'parakeet-'));
    const wavPath = join(dir, 'utterance.wav');
    await writeFile(wavPath, Buffer.from(await audio.arrayBuffer()));

    // Parlance's TS pipeline owns cleanup (fillers, stutters, repairs, spoken
    // symbols), so the native one is off: it would e.g. collapse "dash dash".
    const args = ['transcribe', '--model', MODEL, '--json', '--words', '--no-partials', '--cleanup', 'off'];
    if (hints.length) {
      const vocabPath = join(dir, 'vocab.txt');
      await writeFile(vocabPath, hints.map((h) => h.replace(/[\r\n]+/g, ' ')).join('\n'));
      args.push('--vocab-file', vocabPath);
      if (BOOST) args.push('--boost', BOOST);
    }
    if (context.trim()) args.push('--context', context);
    args.push(wavPath);

    const started = Date.now();
    const { summary, words } = await runCli(args);
    const text = String(summary.text ?? '').trim();
    const low = words.filter((w) => w.confidence < 0.6).map((w) => `${w.text}(${w.confidence.toFixed(2)})`);
    console.log(
      `[${new Date().toLocaleTimeString()}] ${(summary.audio_ms / 1000).toFixed(1)}s audio, ${hints.length} hints -> "${text}" (${Date.now() - started} ms)` +
        (low.length ? `  unsure: ${low.join(' ')}` : ''),
    );
    res.writeHead(200, { ...cors, 'Content-Type': 'application/json' });
    res.end(JSON.stringify(words.length ? { words, text, language: summary.languages?.[0] ?? 'unknown' } : { text, language: summary.languages?.[0] ?? 'unknown' }));
  } catch (e) {
    console.error('transcribe failed:', e.message);
    res.writeHead(500, { ...cors, 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ error: String(e.message) }));
  } finally {
    if (dir) await rm(dir, { recursive: true, force: true });
  }
});

server.listen(PORT, () => {
  console.log(`Parakeet endpoint on http://localhost:${PORT}/transcribe`);
  console.log(`  cli:   ${CLI}`);
  console.log(`  model: ${MODEL}`);
});
