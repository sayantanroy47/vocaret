import { existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { describe, expect, it } from 'vitest';
import { Engine, EngineStartError, transcribeFile, type EngineEvent, type Level } from '../src/index';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '../../..');
const exe = process.platform === 'win32' ? 'vocaret-cli.exe' : 'vocaret-cli';
// The tests that talk to the engine need a built vocaret-cli; they use its
// fake backend, so no model file is needed. Without the CLI they are skipped.
const cli = [process.env.VOCARET_CLI, join(root, 'native/build', exe), join(root, 'native/dist/bin', exe)].find(
  (p): p is string => !!p && existsSync(p),
);
// The release workflow sets VOCARET_REQUIRE_CLI: there, a missing CLI is a failure.
if (!cli && process.env.VOCARET_REQUIRE_CLI) throw new Error('VOCARET_REQUIRE_CLI is set but no vocaret-cli was found');
const withCli = cli ? describe : describe.skip;

/** A 220 Hz tone: the fake backend's sessions use the energy detector, which takes it for speech. */
function tone(seconds: number, rate = 16000): Int16Array {
  const pcm = new Int16Array(Math.round(seconds * rate));
  for (let i = 0; i < pcm.length; i++) pcm[i] = Math.round(Math.sin((2 * Math.PI * 220 * i) / rate) * 12000);
  return pcm;
}

function until<T>(engine: Engine, pick: (e: EngineEvent) => T | undefined): Promise<T> {
  return new Promise((ok) => {
    const off = engine.on('event', (e) => {
      const v = pick(e);
      if (v !== undefined) {
        off();
        ok(v);
      }
    });
  });
}

describe('start() without an engine', () => {
  it('says how to get vocaret-cli when no path is given', async () => {
    const saved = process.env.VOCARET_CLI;
    delete process.env.VOCARET_CLI;
    try {
      await expect(new Engine({ model: 'fake:' }).start()).rejects.toThrow(/VOCARET_CLI/);
    } finally {
      if (saved !== undefined) process.env.VOCARET_CLI = saved;
    }
  });

  it('names a path that does not exist', async () => {
    const start = new Engine({ cli: join(root, 'no-such-cli'), model: 'fake:' }).start();
    await expect(start).rejects.toBeInstanceOf(EngineStartError);
    await expect(start).rejects.toThrow(/no-such-cli/);
  });

  it('ignores calls made while it is not running', () => {
    const engine = new Engine({ cli: 'nowhere', model: 'fake:' });
    engine.pushAudio(new Int16Array(160));
    engine.setContext({ vocabulary: ['Redis'] });
    engine.finish();
    expect(engine.running).toBe(false);
  });
});

withCli('Engine', () => {
  it('reports a missing model file', async () => {
    await expect(new Engine({ cli, model: join(root, 'models/no-such-model.bin') }).start()).rejects.toThrow(
      /Model file not found/,
    );
  });

  it('reports what the engine says when it refuses to start', async () => {
    await expect(new Engine({ cli, model: 'fake:', languages: ['zz'] }).start()).rejects.toThrow(/zz|language/i);
  });

  it('streams a take: partials, a final with words, then finished', async () => {
    const engine = new Engine({ cli, model: 'fake:hello from the engine', cleanup: 'off' });
    const kinds: string[] = [];
    const levels: Level[] = [];
    engine.on('event', (e) => kinds.push(e.kind));
    engine.on('level', (l) => levels.push(l));
    const info = await engine.start();
    expect(info.backend).toBe('fake');
    expect(info.sampleRate).toBe(16000);
    expect(engine.running).toBe(true);

    const final = until(engine, (e) => (e.kind === 'final' ? e : undefined));
    const finished = until(engine, (e) => (e.kind === 'finished' ? e : undefined));
    const pcm = tone(1.2);
    for (let i = 0; i < pcm.length; i += 1600) engine.pushAudio(pcm.subarray(i, i + 1600));
    engine.finish();

    const f = await final;
    expect(f.text).toMatch(/^hello from the engine/);
    expect(f.transcript).toBe(f.text);
    expect(f.words?.length).toBeGreaterThan(0);
    await finished;
    expect(kinds[0]).toBe('speech_start');
    expect(kinds).toContain('speech_end');
    // The audio went in faster than real time, so the level may never be caught above zero.
    expect(levels.length).toBeGreaterThan(0);
    expect(levels[0].bands).toHaveLength(8);

    await engine.stop();
    expect(engine.running).toBe(false);
  });

  it('accepts float samples and answers flush() with flushed', async () => {
    const engine = new Engine({ cli, model: 'fake:one two three four five six', cleanup: 'off', pushToTalk: true });
    await engine.start();
    const final = until(engine, (e) => (e.kind === 'final' ? e : undefined));
    const flushed = until(engine, (e) => (e.kind === 'flushed' ? e : undefined));
    const pcm = tone(1);
    engine.pushAudio(Float32Array.from(pcm, (v) => v / 0x8000));
    engine.flush();
    expect((await final).text).toMatch(/^one two three/);
    await flushed;
    await engine.stop();
  });

  it('emits exit when the process ends', async () => {
    const engine = new Engine({ cli, model: 'fake:' });
    await engine.start();
    const exit = new Promise<number | null>((ok) => engine.on('exit', ok));
    await engine.stop();
    expect(await exit).toBe(0);
  });

  it('transcribes a WAV file in one call', async () => {
    const wav = join(root, 'native/tests/samples/a.wav');
    const r = await transcribeFile(wav, { cli, model: 'fake:the quick brown fox' });
    expect(r.transcript.toLowerCase()).toContain('the quick brown fox');
    expect(r.finals.length).toBeGreaterThan(0);
    expect(r.audioMs).toBeGreaterThan(1000);
  });
});
