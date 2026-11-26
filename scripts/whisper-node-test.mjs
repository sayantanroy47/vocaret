// End-to-end check of the Whisper engine + pipeline in Node.
// Usage: node scripts/whisper-node-test.mjs <file.wav> [more.wav...]   (16 kHz mono 16-bit)
// Env: PARLANCE_CACHE=<dir> for the model cache, PARLANCE_MODEL to override the checkpoint.
import fs from 'node:fs';
import * as tf from '@huggingface/transformers';
import { createWhisperRunner } from '../dist/whisper/index.js';
import { processUtterance, compileVocab } from '../dist/index.js';

function readWav(p) {
  const b = fs.readFileSync(p);
  let o = 12;
  while (o < b.length) {
    const id = b.toString('ascii', o, o + 4);
    const sz = b.readUInt32LE(o + 4);
    if (id === 'data') {
      const n = sz / 2;
      const f = new Float32Array(n);
      for (let i = 0; i < n; i++) f[i] = b.readInt16LE(o + 8 + i * 2) / 32768;
      return f;
    }
    o += 8 + sz;
  }
  throw new Error('no data chunk');
}

const vocab = compileVocab([
  'Redis',
  'Postgres',
  'kubectl',
  { term: 'useState', kind: 'symbol' },
  { term: '@reviewer', kind: 'mention', spoken: ['reviewer agent'] },
  { term: 'payments-svc', spoken: ['payments service', 'payment service'] },
]);

const runner = createWhisperRunner(tf, {
  model: process.env.PARLANCE_MODEL,
  env: process.env.PARLANCE_CACHE ? { cacheDir: process.env.PARLANCE_CACHE } : undefined,
});
let t = Date.now();
await runner.load();
console.log(`loaded in ${Date.now() - t} ms`);

for (const file of process.argv.slice(2)) {
  const audio = readWav(file);
  for (const withHints of [false, true]) {
    t = Date.now();
    const { words } = await runner.transcribe(audio, { hints: withHints ? vocab.hints : [] });
    const ms = Date.now() - t;
    console.log(`\n${file.split(/[\\/]/).pop()}  hints=${withHints}  ${ms} ms for ${(audio.length / 16000).toFixed(1)} s`);
    console.log('  engine :', words.map((w) => (w.confidence < 0.7 ? `${w.text}~${w.confidence.toFixed(2)}${w.alternatives?.length ? `[${w.alternatives.join('|')}]` : ''}` : w.text)).join(' '));
    const plan = processUtterance(words, { vocabulary: vocab });
    for (const s of plan.trace.slice(1)) console.log(`  ${s.stage.padEnd(7)}:`, s.text, s.detail ? `   (${s.detail})` : '');
    for (const a of plan.actions) {
      if (a.type === 'insert') {
        console.log('  insert :', JSON.stringify(a.text));
        for (const sp of a.spans) console.log(`     ${sp.kind.padEnd(9)} "${a.text.slice(sp.start, sp.end)}" alts=${JSON.stringify(sp.alternatives)}`);
      } else console.log('  action :', a.type);
    }
  }
}
