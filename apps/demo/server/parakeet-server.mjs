// Local speech endpoint for the demo: runs the native Parakeet Ultra engine
// (parlance-cli) on each utterance the browser sends. No dependencies.
//
//   node apps/demo/server/parakeet-server.mjs
//
// Env overrides:
//   PARLANCE_CLI    path to parlance-cli executable
//   PARLANCE_MODEL  path to ggml-parakeet-ultra-q6_k.bin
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
const PORT = Number(process.env.PORT ?? 5180);

const cors = {
  'Access-Control-Allow-Origin': '*',
  'Access-Control-Allow-Methods': 'POST, OPTIONS',
  'Access-Control-Allow-Headers': '*',
};

function runCli(wavPath) {
  return new Promise((resolveP, reject) => {
    const p = spawn(CLI, ['transcribe', '--model', MODEL, '--json', wavPath], { windowsHide: true });
    let out = '';
    let err = '';
    p.stdout.on('data', (d) => (out += d));
    p.stderr.on('data', (d) => (err += d));
    p.on('error', reject);
    p.on('close', (code) => {
      if (code !== 0) return reject(new Error(`parlance-cli exited ${code}: ${err.trim()}`));
      // The CLI prints one JSON object per line; the "summary" line holds the full transcript.
      const summary = out
        .split('\n')
        .filter((l) => l.startsWith('{'))
        .map((l) => JSON.parse(l))
        .find((o) => o.type === 'summary');
      if (!summary) return reject(new Error('no summary from parlance-cli'));
      resolveP(summary);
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

    dir = await mkdtemp(join(tmpdir(), 'parakeet-'));
    const wavPath = join(dir, 'utterance.wav');
    await writeFile(wavPath, Buffer.from(await audio.arrayBuffer()));

    const started = Date.now();
    const summary = await runCli(wavPath);
    const text = String(summary.text ?? '').trim();
    console.log(`[${new Date().toLocaleTimeString()}] ${(summary.audio_ms / 1000).toFixed(1)}s audio -> "${text}" (${Date.now() - started} ms)`);
    res.writeHead(200, { ...cors, 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ text, language: summary.languages?.[0] ?? 'unknown' }));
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
