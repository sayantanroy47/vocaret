export const SAMPLE_RATE = 16000;
const FRAME = 512; // 32 ms at 16 kHz

export interface CaptureOptions {
  deviceId?: string;
  /** Called with 16 kHz mono frames of 512 samples and their RMS level. */
  onFrame(frame: Float32Array, rms: number): void;
  /** Use an existing stream instead of getUserMedia (e.g. from the host's device picker). */
  stream?: MediaStream;
}

export interface Capture {
  stop(): void;
  readonly stream: MediaStream;
}

const WORKLET = `
class ParlanceTap extends AudioWorkletProcessor {
  process(inputs) {
    const ch = inputs[0] && inputs[0][0];
    if (ch) this.port.postMessage(ch.slice(0));
    return true;
  }
}
registerProcessor('parlance-tap', ParlanceTap);
`;

/**
 * Microphone → 16 kHz mono frames. Prefers a 16 kHz AudioContext (Chromium
 * resamples for free); falls back to the device rate with a JS resampler, and
 * from AudioWorklet to ScriptProcessor where CSP blocks blob: worklets.
 */
export async function startCapture(opts: CaptureOptions): Promise<Capture> {
  const stream =
    opts.stream ??
    (await navigator.mediaDevices.getUserMedia({
      audio: {
        deviceId: opts.deviceId ? { exact: opts.deviceId } : undefined,
        channelCount: 1,
        echoCancellation: true,
        noiseSuppression: true,
        autoGainControl: true,
      },
    }));

  let ctx: AudioContext;
  let source: MediaStreamAudioSourceNode;
  try {
    ctx = new AudioContext({ sampleRate: SAMPLE_RATE });
    source = ctx.createMediaStreamSource(stream);
  } catch {
    ctx = new AudioContext();
    source = ctx.createMediaStreamSource(stream);
  }
  if (ctx.state === 'suspended') await ctx.resume().catch(() => {});

  const resampler = new Resampler(ctx.sampleRate, SAMPLE_RATE);
  const framer = new Framer(FRAME, (f) => opts.onFrame(f, rms(f)));
  const onChunk = (chunk: Float32Array) => framer.push(resampler.process(chunk));

  let node: AudioNode;
  let cleanupNode = () => {};
  try {
    const url = URL.createObjectURL(new Blob([WORKLET], { type: 'application/javascript' }));
    await ctx.audioWorklet.addModule(url);
    URL.revokeObjectURL(url);
    const w = new AudioWorkletNode(ctx, 'parlance-tap', { numberOfInputs: 1, numberOfOutputs: 0 });
    w.port.onmessage = (e) => onChunk(e.data as Float32Array);
    node = w;
    cleanupNode = () => (w.port.onmessage = null);
  } catch {
    // eslint-disable-next-line deprecation/deprecation
    const sp = ctx.createScriptProcessor(2048, 1, 1);
    sp.onaudioprocess = (e) => onChunk(new Float32Array(e.inputBuffer.getChannelData(0)));
    sp.connect(ctx.destination); // required for ScriptProcessor to run in some engines
    node = sp;
    cleanupNode = () => {
      sp.onaudioprocess = null;
      sp.disconnect();
    };
  }
  source.connect(node);

  return {
    stream,
    stop() {
      cleanupNode();
      try {
        source.disconnect();
      } catch {}
      if (!opts.stream) stream.getTracks().forEach((t) => t.stop());
      void ctx.close().catch(() => {});
    },
  };
}

export function rms(f: Float32Array): number {
  let s = 0;
  for (let i = 0; i < f.length; i++) s += f[i] * f[i];
  return Math.sqrt(s / (f.length || 1));
}

/** Linear-interpolating resampler with state across chunks. */
export class Resampler {
  private ratio: number;
  private pos = 0;
  private last = 0;
  constructor(
    private from: number,
    private to: number,
  ) {
    this.ratio = from / to;
  }
  process(input: Float32Array): Float32Array {
    if (this.from === this.to) return input;
    const out: number[] = [];
    // pos is the fractional read position relative to input[0]; -1 refers to `last`
    while (this.pos < input.length - 1) {
      const i = Math.floor(this.pos);
      const frac = this.pos - i;
      const a = i < 0 ? this.last : input[i];
      const b = input[i + 1];
      out.push(a + (b - a) * frac);
      this.pos += this.ratio;
    }
    this.pos -= input.length;
    this.last = input[input.length - 1] ?? 0;
    return Float32Array.from(out);
  }
}

class Framer {
  private buf: Float32Array;
  private n = 0;
  constructor(
    private size: number,
    private emit: (f: Float32Array) => void,
  ) {
    this.buf = new Float32Array(size);
  }
  push(data: Float32Array) {
    let i = 0;
    while (i < data.length) {
      const take = Math.min(this.size - this.n, data.length - i);
      this.buf.set(data.subarray(i, i + take), this.n);
      this.n += take;
      i += take;
      if (this.n === this.size) {
        this.emit(this.buf.slice(0));
        this.n = 0;
      }
    }
  }
}

/** 16-bit PCM WAV, for engines that want a file upload. */
export function encodeWav(pcm: Float32Array, sampleRate = SAMPLE_RATE): Blob {
  const buf = new ArrayBuffer(44 + pcm.length * 2);
  const v = new DataView(buf);
  const str = (o: number, s: string) => [...s].forEach((c, i) => v.setUint8(o + i, c.charCodeAt(0)));
  str(0, 'RIFF');
  v.setUint32(4, 36 + pcm.length * 2, true);
  str(8, 'WAVE');
  str(12, 'fmt ');
  v.setUint32(16, 16, true);
  v.setUint16(20, 1, true);
  v.setUint16(22, 1, true);
  v.setUint32(24, sampleRate, true);
  v.setUint32(28, sampleRate * 2, true);
  v.setUint16(32, 2, true);
  v.setUint16(34, 16, true);
  str(36, 'data');
  v.setUint32(40, pcm.length * 2, true);
  for (let i = 0; i < pcm.length; i++) v.setInt16(44 + i * 2, Math.max(-1, Math.min(1, pcm[i])) * 0x7fff, true);
  return new Blob([buf], { type: 'audio/wav' });
}

/** Decode any audio file the browser understands to 16 kHz mono. */
export async function decodeToPcm(data: ArrayBuffer): Promise<Float32Array> {
  const ctx = new OfflineAudioContext(1, 1, SAMPLE_RATE);
  const audio = await ctx.decodeAudioData(data.slice(0));
  const off = new OfflineAudioContext(1, Math.ceil(audio.duration * SAMPLE_RATE), SAMPLE_RATE);
  const src = off.createBufferSource();
  src.buffer = audio;
  src.connect(off.destination);
  src.start();
  const rendered = await off.startRendering();
  return rendered.getChannelData(0).slice(0);
}
