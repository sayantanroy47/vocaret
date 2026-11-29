// @vocaret/node: runs the Vocaret engine from Node (Electron main process, a
// server, a script). The engine itself is native; this package starts
// `vocaret-cli stream` as a child process and speaks its protocol:
//
//   stdin   frames of [1 byte type][uint32 LE length][payload]
//   stdout  one JSON object per line: ready, events, levels
//
// It has no dependencies and loads no native addon, so it works in any Node
// 18+ and needs no rebuild per Electron version. `install()` (install.ts)
// downloads the engine and a model; `Engine` finds them without being told.
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process';
import { existsSync } from 'node:fs';
import { installed } from './install';

export {
  install,
  installed,
  defaultDir,
  InstallError,
  PARAKEET_TDT_V3,
  VERSION,
  type InstallOptions,
  type InstallProgress,
  type Installed,
  type ModelSource,
} from './install';

/** Cleanup rules, as `vocaret-cli --cleanup` names them. */
export type CleanupRule = 'fillers' | 'repeats' | 'hygiene' | 'self' | 'symbols' | 'commands' | 'punct' | 'numbers';

export interface EngineOptions {
  /**
   * The model file, e.g. `ggml-parakeet-ultra-q6_k.bin`. Default: the
   * `VOCARET_MODEL` environment variable, then the model `install()` downloaded.
   */
  model?: string;
  /**
   * Path to `vocaret-cli` (in `bin/` of a release archive). Default: the
   * `VOCARET_CLI` environment variable, then the engine `install()` downloaded.
   */
  cli?: string;
  /** The directory `install()` filled, when it is not the default one. Used when `cli` or `model` is not given. */
  dir?: string;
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

/** Bits of `EngineWord.flags`. */
export const WordFlag = {
  /** Matched a vocabulary term. */
  Vocabulary: 1,
  /** Low confidence. */
  Uncertain: 2,
  /** Removed by cleanup: not in `text`. */
  Removed: 4,
} as const;

/** `EngineEvent.join`: how a final attaches to the one before it. */
export const Join = {
  /** The first final with text in this take. */
  First: 0,
  /** Starts a new sentence. */
  Sentence: 1,
  /** Continues the previous final's sentence. */
  Continue: 2,
  /** A final without text. */
  None: 3,
  /** Replaces the previous final's text: the user corrected it in a new utterance. */
  Replace: 4,
} as const;
export type Join = (typeof Join)[keyof typeof Join];

/** `EngineEvent.command`: a voice command spoken as the last sentence of an utterance. */
export const Command = {
  None: 0,
  NewLine: 1,
  NewParagraph: 2,
  /** "Scratch that." */
  Undo: 3,
  /** "Replace X with Y.": `command_target`, `command_replacement`. */
  Replace: 4,
  /** "Delete X.": `command_target`. */
  Delete: 5,
  DeleteLastWord: 6,
  DeleteLastSentence: 7,
  BulletList: 8,
  NumberedList: 9,
  Send: 10,
  Clear: 11,
} as const;
export type Command = (typeof Command)[keyof typeof Command];

export interface EngineWord {
  text: string;
  start_ms: number;
  end_ms: number;
  /** 0..1 */
  confidence: number;
  /** `WordFlag` bits. */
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
  /** How a final attaches to the previous one: a `Join` value. */
  join?: number;
  /** A voice command on a final: a `Command` value. Its words are not in `text` or `transcript`. */
  command?: number;
  command_target?: string;
  command_replacement?: string;
  /** The command as it was spoken, to dictate instead when it cannot be applied. */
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
  /** The draft before the caret. The engine uses its last 400 characters. */
  precedingText?: string;
  /** Replaces the vocabulary. At most 1000 terms of at most 256 bytes; what is over is left out. */
  vocabulary?: string[];
}

/** A call the session refused, for example `flush()` while a take is finishing. */
export interface Rejection {
  command: 'context' | 'finish' | 'flush' | 'reset' | 'cancel';
  /** The native status code (`vocaret_status`). */
  status: number;
  message: string;
}

interface Handlers {
  ready: (info: ReadyInfo) => void;
  event: (event: EngineEvent) => void;
  level: (level: Level) => void;
  /**
   * The session refused a call, so the event that would answer it
   * (`flushed`, `finished`, `cancelled`) will not come.
   */
  rejected: (rejection: Rejection) => void;
  /** A line the engine wrote to stderr (warnings, errors). */
  log: (line: string) => void;
  /** The process ended. `code` is null when it was killed. */
  exit: (code: number | null) => void;
}

const STATES: Level['state'][] = ['listening', 'speech', 'finalizing', 'finished', 'cancelled'];
// Limits of the native context (vocaret_context): a term over the size, or a
// list over the count, would make the engine refuse the whole context.
const MAX_TERMS = 1000;
const MAX_TERM_BYTES = 256;

function cleanTerms(terms: readonly string[] | undefined, separators: RegExp): string[] {
  return (terms ?? [])
    .map((t) => t.replace(separators, ' ').trim())
    .filter((t) => t && Buffer.byteLength(t, 'utf8') <= MAX_TERM_BYTES)
    .slice(0, MAX_TERMS);
}

/** Thrown by `start()` and `transcribeFile()`; `message` says what to fix. */
export class EngineStartError extends Error {
  constructor(message: string) {
    super(message);
    this.name = 'EngineStartError';
  }
}

/**
 * Splits an event's `transcript` into the text that will not change any more
 * and the live tail (the utterance still being spoken), for hosts that render
 * the transcript themselves: show `settled` as it is and `live` dimmed.
 */
export function splitTranscript(event: Pick<EngineEvent, 'transcript' | 'transcript_stable_bytes'>): {
  settled: string;
  live: string;
} {
  const bytes = Buffer.from(event.transcript ?? '', 'utf8');
  let cut = Math.max(0, Math.min(event.transcript_stable_bytes ?? 0, bytes.length));
  while (cut > 0 && cut < bytes.length && (bytes[cut] & 0xc0) === 0x80) cut--; // never inside a character
  return { settled: bytes.toString('utf8', 0, cut), live: bytes.toString('utf8', cut) };
}

const HOW_TO_INSTALL = 'Run `npx @vocaret/node install` (or call `install()`) to download it';

/** Where the binary and the model are: what was passed, the environment, then what `install()` downloaded. */
function locate(o: Pick<EngineOptions, 'cli' | 'model' | 'dir'>): { cli: string; model: string } {
  let cli = o.cli ?? process.env.VOCARET_CLI;
  let model = o.model ?? process.env.VOCARET_MODEL;
  if (!cli || !model) {
    const found = installed(o.dir);
    cli ??= found.cli ?? undefined;
    model ??= found.model ?? undefined;
  }
  if (!cli) {
    throw new EngineStartError(
      `No vocaret-cli found. ${HOW_TO_INSTALL}, or pass \`cli\` (it is in bin/ of a release archive: https://github.com/sayantanroy47/vocaret/releases), or set VOCARET_CLI.`,
    );
  }
  if (!existsSync(cli)) throw new EngineStartError(`vocaret-cli not found at ${cli}`);
  if (!model) throw new EngineStartError(`No model file found. ${HOW_TO_INSTALL}, or pass \`model\`, or set VOCARET_MODEL.`);
  if (!model.startsWith('fake:') && !existsSync(model)) throw new EngineStartError(`Model file not found at ${model}`);
  return { cli, model };
}

function cliArgs(o: EngineOptions, model: string): string[] {
  const args = ['stream', '--model', model, '--lang', (o.languages ?? ['en']).join(',')];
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
 * const engine = new Engine({ languages: ['en', 'de'] });   // the engine and model from install()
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
    rejected: new Set(),
    log: new Set(),
    exit: new Set(),
  };
  private readyInfo: ReadyInfo | null = null;

  private readonly options: EngineOptions;

  constructor(options: EngineOptions = {}) {
    this.options = options;
  }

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
    let cli: string;
    let model: string;
    try {
      ({ cli, model } = locate(this.options));
    } catch (err) {
      return Promise.reject(err);
    }

    return new Promise<ReadyInfo>((resolve, reject) => {
      const proc = spawn(cli, cliArgs(this.options, model), { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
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
          } else if (msg.type === 'rejected') {
            this.emit('rejected', {
              command: msg.command as Rejection['command'],
              status: Number(msg.status),
              message: String(msg.message ?? ''),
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

      // 'close', not 'exit': it comes after the last line of output, so
      // every event the engine wrote is delivered before `exit`.
      proc.on('close', (code) => {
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
    const terms = cleanTerms(context.vocabulary, /[\r\n\0]+/g);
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
      proc.once('close', () => {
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
export function transcribeFile(wavPath: string, options: TranscribeOptions = {}): Promise<TranscribeResult> {
  let cli: string;
  let model: string;
  try {
    ({ cli, model } = locate(options));
  } catch (err) {
    return Promise.reject(err);
  }
  if (!existsSync(wavPath)) return Promise.reject(new EngineStartError(`Audio file not found at ${wavPath}`));
  const args = cliArgs(options, model).filter((a, i, all) => a !== '--rate' && all[i - 1] !== '--rate');
  args[0] = 'transcribe';
  args.push('--json', '--no-partials');
  // The list is comma-separated on the command line.
  const terms = cleanTerms(options.vocabulary, /[,\r\n\0]+/g);
  if (terms.length) args.push('--vocab', terms.join(','));
  args.push(wavPath);
  return new Promise((resolve, reject) => {
    const proc = spawn(cli, args, { stdio: ['ignore', 'pipe', 'pipe'], windowsHide: true });
    let out = '';
    let err = '';
    proc.stdout.setEncoding('utf8').on('data', (d: string) => (out += d));
    proc.stderr.setEncoding('utf8').on('data', (d: string) => (err = (err + d).slice(-2000)));
    proc.on('error', (e) => reject(new EngineStartError(`Could not run ${cli}: ${e.message}`)));
    // 'close': the summary is the last line written, and 'exit' can come before it is read.
    proc.on('close', (code) => {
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
        reject(new EngineStartError(detail || `vocaret-cli exited with status ${code}`));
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
