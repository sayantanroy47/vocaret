// @vocaret/node: runs the Vocaret engine from Node (Electron main process, a
// server, a script). The engine itself is native; this package starts
// `vocaret-cli stream` as a child process and speaks its protocol:
//
//   stdin   frames of [1 byte type][uint32 LE length][payload]
//   stdout  one JSON object per line: ready, events, levels
//
// It has no dependencies and loads no native addon, so it works in any Node
// 18+ and needs no rebuild per Electron version.
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process';
import { existsSync } from 'node:fs';

/** Cleanup rules, as `vocaret-cli --cleanup` names them. */
export type CleanupRule = 'fillers' | 'repeats' | 'hygiene' | 'self' | 'symbols' | 'commands' | 'punct' | 'numbers';

export interface EngineOptions {
  /** The model file, e.g. `ggml-parakeet-ultra-q6_k.bin`. */
  model: string;
  /** Path to `vocaret-cli` (in `bin/` of a release archive). Default: the `VOCARET_CLI` environment variable. */
  cli?: string;
  /** Languages the user speaks, ISO-639-1. Default `['en']`. */
  languages?: string[];
  /** Sample rate of the audio you push, in Hz. The engine resamples. Default 16000. */
  sampleRate?: number;
  /** `'default'`, `'off'`, or the rules to apply. Default `'default'`. */
  cleanup?: 'default' | 'off' | CleanupRule[];
  /**
   * No automatic end of utterance: everything pushed until `flush()` or
   * `finish()` is one utterance. Call `flush()` when the key is released.
   */
  pushToTalk?: boolean;
  /** Per-word timings, confidence and corrections on finals. Default true. */
  wordDetails?: boolean;
  /** Live text while the user speaks. Default true. */
  partials?: boolean;
  /** Compute threads per decode. Default: the physical cores, at most 8. */
  threads?: number;
  /**
   * Run one short decode while loading, so the first real utterance is not
   * slowed by one-time setup. Default true; adds a fraction of a second to `start()`.
   */
  warmup?: boolean;
  /** Terms the user is likely to say, written as they should appear. Replace later with `setContext`. */
  vocabulary?: string[];
  /** Extra `vocaret-cli stream` arguments, for options this type does not cover. */
  args?: string[];
}

/** Printed once when the model is loaded and the session is open. */
export interface ReadyInfo {
  /** `parakeet`, `whisper` or `fake`. */
  backend: string;
  /** For example `parakeet-tdt-0.6b-v3`. */
  modelType: string;
  modelLoadMs: number;
  sampleRate: number;
}

export interface EngineWord {
  text: string;
  start_ms: number;
  end_ms: number;
  /** 0..1 */
  confidence: number;
  /** Bit 1: vocabulary term. Bit 2: uncertain. Bit 4: removed by cleanup. */
  flags: number;
  /** What was heard where a stage rewrote the word. */
  original?: string;
}

export type EventKind =
  | 'speech_start'
  | 'partial'
  | 'speech_end'
  | 'final'
  | 'finished'
  | 'flushed'
  | 'cancelled'
  | 'overrun'
  | 'error';

/**
 * One engine event, with the field names of the native `vocaret_event`.
 * `@vocaret/composer`'s `handle()` takes these as they are.
 */
export interface EngineEvent {
  kind: EventKind;
  seq: number;
  /** Increments on `reset()` and after each finished take. */
  generation: number;
  utterance: number;
  /** This utterance's text (cleaned). */
  text: string;
  /** The decoder's text, when cleanup changed it. */
  verbatim_text?: string;
  /** The whole take so far: finished utterances joined, then the live one. */
  transcript?: string;
  /** UTF-8 bytes of `transcript` that will not change any more. */
  transcript_stable_bytes?: number;
  /** How a final attaches to the previous one: 0 first, 1 sentence, 2 continue, 3 none, 4 replace. */
  join?: number;
  /** A voice command (`VOCARET_COMMAND_*`), on finals. */
  command?: number;
  command_target?: string;
  command_replacement?: string;
  command_said?: string;
  stable_bytes: number;
  language: string;
  language_confidence: number;
  confidence: number;
  audio_start_ms: number;
  audio_end_ms: number;
  decode_ms: number;
  latency_ms: number;
  /** `overrun` events: how much audio was dropped. */
  dropped_ms: number;
  /** `error` events. */
  status?: number;
  message?: string;
  words?: EngineWord[];
}

/** Microphone level, about 30 times a second while audio arrives. All values 0..1. */
export interface Level {
  state: 'listening' | 'speech' | 'finalizing' | 'finished' | 'cancelled';
  rms: number;
  peak: number;
  speechProb: number;
  /** Eight log-spaced bands, about 80 Hz to 7.6 kHz. */
  bands: number[];
  /** Audio pushed in this take. */
  audioMs: number;
}

export interface EngineContext {
  /** The draft before the caret. */
  precedingText?: string;
  /** Replaces the vocabulary. */
  vocabulary?: string[];
}

interface Handlers {
  ready: (info: ReadyInfo) => void;
  event: (event: EngineEvent) => void;
  level: (level: Level) => void;
  /** A line the engine wrote to stderr (warnings, errors). */
  log: (line: string) => void;
  /** The process ended. `code` is null when it was killed. */
  exit: (code: number | null) => void;
}

const STATES: Level['state'][] = ['listening', 'speech', 'finalizing', 'finished', 'cancelled'];

/** Thrown by `start()`; `message` says what to fix. */
export class EngineStartError extends Error {
  constructor(message: string) {
    super(message);
    this.name = 'EngineStartError';
  }
}

function cliArgs(o: EngineOptions): string[] {
  const args = ['stream', '--model', o.model, '--lang', (o.languages ?? ['en']).join(',')];
  args.push('--rate', String(o.sampleRate ?? 16000));
  const cleanup = o.cleanup ?? 'default';
  args.push('--cleanup', typeof cleanup === 'string' ? cleanup : cleanup.length ? cleanup.join(',') : 'off');
  if (o.wordDetails !== false) args.push('--words');
  if (o.partials === false) args.push('--no-partials');
  if (o.pushToTalk) args.push('--vad', 'off');
  if (o.threads) args.push('--threads', String(o.threads));
  if (o.warmup !== false) args.push('--warmup');
  return args.concat(o.args ?? []);
}

/**
 * One engine process holding one dictation session.
 *
 * ```ts
 * const engine = new Engine({ cli, model, languages: ['en', 'de'] });
 * engine.on('event', (e) => window.webContents.send('vocaret', e));
 * await engine.start();
 * engine.pushAudio(pcm);     // Int16Array or Float32Array, mono
 * engine.finish();           // the user stopped: last final, then `finished`
 * ```
 *
 * A take runs from the first audio to `finished` (or `cancelled`); after
 * that the session is ready for the next take.
 */
export class Engine {
  private proc: ChildProcessWithoutNullStreams | null = null;
  private readonly listeners: { [K in keyof Handlers]: Set<Handlers[K]> } = {
    ready: new Set(),
    event: new Set(),
    level: new Set(),
    log: new Set(),
    exit: new Set(),
  };
  private readyInfo: ReadyInfo | null = null;

  constructor(private readonly options: EngineOptions) {}

  /** Subscribe. Returns a function that unsubscribes. */
  on<K extends keyof Handlers>(type: K, fn: Handlers[K]): () => void {
    this.listeners[type].add(fn);
    return () => void this.listeners[type].delete(fn);
  }

  private emit<K extends keyof Handlers>(type: K, ...args: Parameters<Handlers[K]>): void {
    for (const fn of [...this.listeners[type]]) (fn as (...a: Parameters<Handlers[K]>) => void)(...args);
  }

  /** True between a successful `start()` and the process ending. */
  get running(): boolean {
    return this.proc !== null && this.readyInfo !== null;
  }

  /** What the engine reported when it became ready, or null. */
  get info(): ReadyInfo | null {
    return this.readyInfo;
  }

  /**
   * Starts the process and loads the model. Resolves when the session is
   * open (about 0.2 s for Parakeet); rejects with an `EngineStartError` that
   * says what is missing or what the engine reported.
   */
  start(): Promise<ReadyInfo> {
    if (this.proc) return Promise.reject(new EngineStartError('The engine is already started.'));
    const cli = this.options.cli ?? process.env.VOCARET_CLI;
    if (!cli) {
      return Promise.reject(
        new EngineStartError(
          'No path to vocaret-cli. Pass `cli`, or set VOCARET_CLI. It is in bin/ of a release archive: https://github.com/sayantanroy47/vocaret/releases',
        ),
      );
    }
    if (!existsSync(cli)) return Promise.reject(new EngineStartError(`vocaret-cli not found at ${cli}`));
    const model = this.options.model;
    if (!model.startsWith('fake:') && !existsSync(model)) {
      return Promise.reject(new EngineStartError(`Model file not found at ${model}`));
    }

    return new Promise<ReadyInfo>((resolve, reject) => {
      const proc = spawn(cli, cliArgs(this.options), { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
      this.proc = proc;
      let settled = false;
      let stderrTail = '';
      let pending = '';

      proc.stdout.setEncoding('utf8');
      proc.stdout.on('data', (chunk: string) => {
        pending += chunk;
        let nl: number;
        while ((nl = pending.indexOf('\n')) >= 0) {
          const line = pending.slice(0, nl).trim();
          pending = pending.slice(nl + 1);
          if (!line) continue;
          let msg: Record<string, unknown>;
          try {
            msg = JSON.parse(line);
          } catch {
            continue;
          }
          if (msg.type === 'ready') {
            this.readyInfo = {
              backend: String(msg.backend),
              modelType: String(msg.model_type),
              modelLoadMs: Number(msg.model_load_ms),
              sampleRate: Number(msg.rate),
            };
            if (this.options.vocabulary?.length) this.setContext({ vocabulary: this.options.vocabulary });
            settled = true;
            resolve(this.readyInfo);
            this.emit('ready', this.readyInfo);
          } else if (msg.type === 'event') {
            const { type: _type, file: _file, t_ms: _t, ...event } = msg;
            this.emit('event', event as unknown as EngineEvent);
          } else if (msg.type === 'level') {
            this.emit('level', {
              state: STATES[Number(msg.state)] ?? 'listening',
              rms: Number(msg.rms),
              peak: Number(msg.peak),
              speechProb: Number(msg.speech_prob),
              bands: msg.bands as number[],
              audioMs: Number(msg.audio_ms),
            });
          }
        }
      });

      proc.stderr.setEncoding('utf8');
      proc.stderr.on('data', (chunk: string) => {
        stderrTail = (stderrTail + chunk).slice(-2000);
        for (const line of chunk.split(/\r?\n/)) if (line) this.emit('log', line);
      });

      // Writing to a process that has gone away must not throw in the host.
      proc.stdin.on('error', () => {});

      proc.on('error', (err) => {
        if (this.proc === proc) this.proc = null;
        this.readyInfo = null;
        if (!settled) {
          settled = true;
          reject(new EngineStartError(`Could not run ${cli}: ${err.message}`));
        }
      });

      proc.on('exit', (code) => {
        if (this.proc === proc) this.proc = null;
        this.readyInfo = null;
        if (!settled) {
          settled = true;
          const detail = stderrTail.trim().split(/\r?\n/).slice(-3).join(' ');
          reject(new EngineStartError(detail || `vocaret-cli exited with status ${code} before it was ready`));
        }
        this.emit('exit', code);
      });
    });
  }

  private frame(type: string, payload?: Uint8Array): void {
    const proc = this.proc;
    if (!proc || proc.stdin.destroyed || !proc.stdin.writable) return;
    const head = Buffer.alloc(5);
    head.write(type, 0, 'latin1');
    head.writeUInt32LE(payload?.byteLength ?? 0, 1);
    proc.stdin.write(payload?.byteLength ? Buffer.concat([head, payload]) : head);
  }

  /**
   * Mono audio at `sampleRate`: 16-bit samples (`Int16Array`, or bytes of
   * little-endian int16 in a `Buffer`/`ArrayBuffer`) or `Float32Array` in
   * -1..1. Any block size. Ignored when the engine is not running.
   */
  pushAudio(pcm: Int16Array | Float32Array | ArrayBuffer | Uint8Array): void {
    let bytes: Uint8Array;
    if (pcm instanceof Float32Array) {
      const out = new Int16Array(pcm.length);
      for (let i = 0; i < pcm.length; i++) {
        const v = pcm[i];
        out[i] = v >= 1 ? 0x7fff : v <= -1 ? -0x8000 : Math.round(v * 0x7fff);
      }
      bytes = new Uint8Array(out.buffer);
    } else if (pcm instanceof ArrayBuffer) {
      bytes = new Uint8Array(pcm);
    } else {
      bytes = new Uint8Array(pcm.buffer, pcm.byteOffset, pcm.byteLength);
    }
    if (bytes.byteLength) this.frame('A', bytes);
  }

  /** Replaces what the engine knows about the draft. Applies from the next decode. */
  setContext(context: EngineContext): void {
    const text = (context.precedingText ?? '').replace(/\0/g, ' ').slice(-400);
    const terms = (context.vocabulary ?? []).map((t) => t.replace(/[\r\n\0]+/g, ' ').trim()).filter(Boolean);
    this.frame('X', Buffer.concat([Buffer.from(text), Buffer.from([0]), Buffer.from(terms.join('\n'))]));
  }

  /** The user stopped dictating: the rest is decoded, then `finished` arrives. */
  finish(): void {
    this.frame('F');
  }

  /**
   * "Final now": the utterance in progress ends at the audio pushed so far,
   * its final arrives without the end-of-speech wait, then `flushed`. The
   * take goes on. For a push-to-talk key release or a send button.
   */
  flush(): void {
    this.frame('U');
  }

  /** Drop everything and start a new take. */
  reset(): void {
    this.frame('R');
  }

  /** Abort the take: `cancelled` arrives, no more text. */
  cancel(): void {
    this.frame('C');
  }

  /** Ends the process. Resolves when it has exited. */
  stop(): Promise<void> {
    const proc = this.proc;
    if (!proc) return Promise.resolve();
    return new Promise<void>((resolve) => {
      const kill = setTimeout(() => proc.kill(), 2000);
      proc.once('exit', () => {
        clearTimeout(kill);
        resolve();
      });
      try {
        proc.stdin.end(Buffer.from([0x51, 0, 0, 0, 0])); // 'Q'
      } catch {
        proc.kill();
      }
    });
  }
}

export interface TranscribeOptions extends Omit<EngineOptions, 'sampleRate' | 'pushToTalk' | 'partials'> {}

export interface TranscribeResult {
  /** The whole recording as one cleaned string. */
  transcript: string;
  /** One final per utterance. */
  finals: EngineEvent[];
  languages: string[];
  audioMs: number;
  /** Time spent decoding. */
  decodeMs: number;
}

/**
 * Transcribes one WAV file (16/24/32-bit PCM or float, any rate, any channel
 * count) and resolves with the text. For recordings and smoke tests; use
 * `Engine` for live dictation.
 */
export function transcribeFile(wavPath: string, options: TranscribeOptions): Promise<TranscribeResult> {
  const cli = options.cli ?? process.env.VOCARET_CLI;
  if (!cli) return Promise.reject(new EngineStartError('No path to vocaret-cli. Pass `cli`, or set VOCARET_CLI.'));
  if (!existsSync(cli)) return Promise.reject(new EngineStartError(`vocaret-cli not found at ${cli}`));
  if (!existsSync(wavPath)) return Promise.reject(new EngineStartError(`Audio file not found at ${wavPath}`));
  const args = cliArgs(options).filter((a, i, all) => a !== '--rate' && all[i - 1] !== '--rate');
  args[0] = 'transcribe';
  args.push('--json', '--no-partials');
  if (options.vocabulary?.length) args.push('--vocab', options.vocabulary.join(','));
  args.push(wavPath);
  return new Promise((resolve, reject) => {
    const proc = spawn(cli, args, { stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true });
    let out = '';
    let err = '';
    proc.stdout.setEncoding('utf8').on('data', (d: string) => (out += d));
    proc.stderr.setEncoding('utf8').on('data', (d: string) => (err = (err + d).slice(-2000)));
    proc.on('error', (e) => reject(new EngineStartError(`Could not run ${cli}: ${e.message}`)));
    proc.on('exit', (code) => {
      const finals: EngineEvent[] = [];
      let summary: Record<string, unknown> | null = null;
      for (const line of out.split('\n')) {
        if (!line.trim()) continue;
        try {
          const msg = JSON.parse(line);
          if (msg.type === 'event' && msg.kind === 'final') finals.push(msg);
          if (msg.type === 'summary') summary = msg;
        } catch {}
      }
      if (!summary) {
        const detail = err.trim().split(/\r?\n/).slice(-3).join(' ');
        reject(new Error(detail || `vocaret-cli exited with status ${code}`));
        return;
      }
      resolve({
        transcript: String(summary.transcript ?? ''),
        finals,
        languages: (summary.languages as string[]) ?? [],
        audioMs: Number(summary.audio_ms),
        decodeMs: Number(summary.decode_ms_total),
      });
    });
  });
}
