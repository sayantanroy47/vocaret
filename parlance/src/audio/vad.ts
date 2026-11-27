import { SAMPLE_RATE } from './capture';

export interface VadOptions {
  /** Silence that ends an utterance. Default 750 ms. */
  endSilenceMs: number;
  /** Utterances with less voiced audio than this are dropped (coughs, clicks). Default 220 ms. */
  minSpeechMs: number;
  /** Audio kept from before speech onset so first syllables aren't clipped. Default 300 ms. */
  preRollMs: number;
  /** Force a cut so a single decode stays inside Whisper's 30 s window. Default 25 s. */
  maxUtteranceMs: number;
  /** Absolute RMS floor for speech. Default 0.012. */
  minRms: number;
  /** Speech = RMS above noise floor × this. Default 3. */
  ratio: number;
}

export type VadEvent =
  | { type: 'start' }
  | { type: 'end'; audio: Float32Array; voicedMs: number }
  | { type: 'drop' };

/**
 * Energy VAD with an adaptive noise floor. Cheap, dependency-free and good
 * enough to gate Whisper (which hallucinates on silence). Swap in a neural
 * VAD by driving the session's `feedAudio` yourself.
 */
export class Vad {
  opts: VadOptions;
  private floor = 0.004;
  private speaking = false;
  private chunks: Float32Array[] = [];
  private pre: Float32Array[] = [];
  private silentMs = 0;
  private voicedMs = 0;
  private hot = 0;

  constructor(opts: Partial<VadOptions> = {}) {
    this.opts = { endSilenceMs: 750, minSpeechMs: 220, preRollMs: 300, maxUtteranceMs: 25000, minRms: 0.012, ratio: 3, ...opts };
  }

  get isSpeaking() {
    return this.speaking;
  }

  /** Audio of the utterance in progress (for interim decodes). */
  current(): Float32Array | null {
    return this.speaking ? concat(this.chunks) : null;
  }

  push(frame: Float32Array, level: number): VadEvent | null {
    const ms = (frame.length / SAMPLE_RATE) * 1000;
    const threshold = Math.max(this.opts.minRms, this.floor * this.opts.ratio);
    const voiced = level > threshold;
    const stillVoiced = level > threshold * 0.6;

    if (!this.speaking) {
      // track noise floor only when not speaking
      this.floor = this.floor * 0.95 + Math.min(level, threshold) * 0.05;
      this.pre.push(frame);
      const keep = Math.ceil(this.opts.preRollMs / ms);
      while (this.pre.length > keep) this.pre.shift();
      this.hot = voiced ? this.hot + 1 : 0;
      if (this.hot >= 2) {
        this.speaking = true;
        this.chunks = [...this.pre];
        this.pre = [];
        this.silentMs = 0;
        this.voicedMs = this.hot * ms;
        return { type: 'start' };
      }
      return null;
    }

    this.chunks.push(frame);
    if (stillVoiced) {
      this.silentMs = 0;
      if (voiced) this.voicedMs += ms;
    } else this.silentMs += ms;

    const total = this.chunks.length * ms;
    if (this.silentMs >= this.opts.endSilenceMs || total >= this.opts.maxUtteranceMs) return this.finish();
    return null;
  }

  /** End the current utterance now (push-to-talk release, stop()). */
  flush(): VadEvent | null {
    return this.speaking ? this.finish() : null;
  }

  reset() {
    this.speaking = false;
    this.chunks = [];
    this.pre = [];
    this.hot = 0;
  }

  private finish(): VadEvent {
    const audio = concat(this.chunks);
    const voicedMs = this.voicedMs;
    this.speaking = false;
    this.chunks = [];
    this.hot = 0;
    if (voicedMs < this.opts.minSpeechMs) return { type: 'drop' };
    return { type: 'end', audio, voicedMs };
  }
}

export function concat(chunks: Float32Array[]): Float32Array {
  let n = 0;
  for (const c of chunks) n += c.length;
  const out = new Float32Array(n);
  let o = 0;
  for (const c of chunks) {
    out.set(c, o);
    o += c.length;
  }
  return out;
}
