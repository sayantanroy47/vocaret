import type { MicLevel } from '../src/index';
import { BAND_HZ } from './sim';

const clamp = (v: number) => (v < 0 ? 0 : v > 1 ? 1 : v);
const map = (db: number, lo: number, hi: number) => clamp((db - lo) / (hi - lo));
const approach = (c: number, t: number, dt: number, tau: number) => c + (t - c) * (1 - Math.exp(-dt / tau));

/**
 * Demo-only microphone source: Web Audio AnalyserNode -> the same 8 log
 * bands + rms/peak/speechProb shape the native engine produces.
 */
export class LiveMic {
  readonly level: MicLevel = { rms: 0, peak: 0, speechProb: 0, bands: new Array(8).fill(0) };
  private ctx: AudioContext | null = null;
  private stream: MediaStream | null = null;
  private analyser: AnalyserNode | null = null;
  private freq = new Float32Array(0);
  private time = new Float32Array(0);
  private edges: [number, number][] = [];
  private noise = -60;
  private bandS = new Float32Array(8);

  get running() {
    return !!this.ctx;
  }

  async start(): Promise<void> {
    this.stream = await navigator.mediaDevices.getUserMedia({ audio: { echoCancellation: true, noiseSuppression: true } });
    this.ctx = new AudioContext();
    const src = this.ctx.createMediaStreamSource(this.stream);
    this.analyser = this.ctx.createAnalyser();
    this.analyser.fftSize = 2048;
    this.analyser.smoothingTimeConstant = 0.4;
    src.connect(this.analyser);
    this.freq = new Float32Array(this.analyser.frequencyBinCount);
    this.time = new Float32Array(this.analyser.fftSize);
    const binHz = this.ctx.sampleRate / this.analyser.fftSize;
    this.edges = BAND_HZ.map((hz, i) => {
      const lo = i === 0 ? 60 : Math.sqrt(BAND_HZ[i - 1] * hz);
      const hi = i === 7 ? 8000 : Math.sqrt(BAND_HZ[i + 1] * hz);
      return [Math.max(1, Math.floor(lo / binHz)), Math.max(2, Math.ceil(hi / binHz))];
    });
  }

  stop() {
    this.stream?.getTracks().forEach((t) => t.stop());
    void this.ctx?.close();
    this.ctx = null;
    this.analyser = null;
    this.stream = null;
  }

  step(dt: number): MicLevel {
    const L = this.level;
    const an = this.analyser;
    if (!an) return L;
    an.getFloatFrequencyData(this.freq);
    an.getFloatTimeDomainData(this.time);
    let voice = 0;
    let total = 0;
    for (let i = 0; i < 8; i++) {
      const [a, b] = this.edges[i];
      let p = 0;
      for (let k = a; k < b; k++) p += Math.pow(10, this.freq[k] / 10);
      const db = 10 * Math.log10(p / Math.max(1, b - a) + 1e-12);
      const v = map(db, -88, -32);
      this.bandS[i] = approach(this.bandS[i], v, dt, v > this.bandS[i] ? 0.03 : 0.09);
      L.bands[i] = this.bandS[i];
      total += v;
      if (i >= 2 && i <= 5) voice += v;
    }
    let s = 0;
    for (let k = 0; k < this.time.length; k++) s += this.time[k] * this.time[k];
    const db = 20 * Math.log10(Math.sqrt(s / this.time.length) + 1e-9);
    // Slow-rising, fast-falling noise floor tracker.
    this.noise = db < this.noise ? approach(this.noise, db, dt, 0.3) : approach(this.noise, db, dt, 6);
    const rmsT = map(db, -58, -14);
    L.rms = approach(L.rms, rmsT, dt, rmsT > L.rms ? 0.03 : 0.12);
    L.peak = L.rms > L.peak ? L.rms : Math.max(L.rms, L.peak - dt * 0.6);
    const voiced = db > this.noise + 9 && db > -52 && voice / Math.max(1e-3, total) > 0.4;
    L.speechProb = approach(L.speechProb, voiced ? 1 : 0, dt, voiced ? 0.08 : 0.35);
    return L;
  }
}
