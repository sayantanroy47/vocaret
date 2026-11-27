import type { MicLevel } from '../src/index';

/** Band centres, log-spaced 80 Hz .. 7.6 kHz (matches the native engine). */
export const BAND_HZ = Array.from({ length: 8 }, (_, i) => 80 * Math.pow(7600 / 80, i / 7));

const VOWELS: [number, number][] = [
  [730, 1090], // a
  [270, 2290], // i
  [300, 870], // u
  [530, 1840], // e
  [570, 840], // o
  [660, 1720], // ae
  [440, 1020], // schwa-ish
];

const rand = (a: number, b: number) => a + Math.random() * (b - a);
const clamp = (v: number) => (v < 0 ? 0 : v > 1 ? 1 : v);
const gauss = (hz: number, centre: number, sigmaOct: number) => {
  const d = Math.log2(hz / centre) / sigmaOct;
  return Math.exp(-0.5 * d * d);
};
const approach = (c: number, t: number, dt: number, tau: number) => c + (t - c) * (1 - Math.exp(-dt / tau));

/**
 * A speech-like level source: talk spurts and pauses, syllables at ~3.5-5.5 Hz
 * with sharp attacks, gliding vowel formants, occasional fricatives and a
 * pitch harmonic. Produces the same MicLevel the native engine does.
 */
export class SpeechSim {
  readonly level: MicLevel = { rms: 0, peak: 0, speechProb: 0, bands: new Array(8).fill(0) };
  private talking = true;
  private modeLeft = rand(1.6, 3.2);
  private sylLeft = 0.05;
  private sylAge = 1;
  private sylAmp = 0;
  private sylDecay = 0.13;
  private fric = false;
  private f1 = 500;
  private f2 = 1500;
  private tf1 = 500;
  private tf2 = 1500;
  private f0 = 150;
  private bandState = new Float32Array(8);

  /** True while inside a talk spurt (drives the demo's speech state). */
  get speaking() {
    return this.level.speechProb > 0.5;
  }

  step(dt: number): MicLevel {
    dt = Math.min(dt, 0.1);
    this.modeLeft -= dt;
    if (this.modeLeft <= 0) {
      this.talking = !this.talking;
      this.modeLeft = this.talking ? rand(1.3, 3.6) : rand(0.45, 1.6);
      if (this.talking) this.sylLeft = rand(0.02, 0.1);
    }
    if (this.talking) {
      this.sylLeft -= dt;
      if (this.sylLeft <= 0) {
        this.sylLeft = 1 / rand(3.4, 5.6);
        this.sylAge = 0;
        this.sylAmp = rand(0.5, 1) * (Math.random() < 0.12 ? 0.55 : 1);
        this.sylDecay = rand(0.09, 0.17);
        this.fric = Math.random() < 0.2;
        const v = VOWELS[(Math.random() * VOWELS.length) | 0];
        this.tf1 = v[0] * rand(0.92, 1.08);
        this.tf2 = v[1] * rand(0.92, 1.08);
        this.f0 = approach(this.f0, rand(115, 215), 1, 0.6);
      }
    }
    this.sylAge += dt;
    this.f1 = approach(this.f1, this.tf1, dt, 0.05);
    this.f2 = approach(this.f2, this.tf2, dt, 0.05);
    const att = 0.03;
    const env = this.sylAge < att ? this.sylAge / att : Math.exp(-(this.sylAge - att) / this.sylDecay);
    const e = env * this.sylAmp;

    const L = this.level;
    for (let i = 0; i < 8; i++) {
      const hz = BAND_HZ[i];
      let v =
        e * (0.8 * gauss(hz, this.f1, 0.55) + 0.6 * gauss(hz, this.f2, 0.5) + 0.5 * gauss(hz, this.f0, 0.6) + 0.28 * gauss(hz, this.f0 * 2.2, 0.6));
      if (this.fric) v += env * 0.75 * gauss(hz, 5600, 0.6) * (this.sylAge < 0.09 ? 1 : 0.35);
      v += 0.025 + Math.random() * 0.03;
      v = clamp(Math.pow(v, 0.8));
      this.bandState[i] = approach(this.bandState[i], v, dt, v > this.bandState[i] ? 0.02 : 0.07);
      L.bands[i] = this.bandState[i];
    }
    const rmsT = clamp(0.05 + 0.82 * e * (this.fric ? 0.75 : 1) + Math.random() * 0.02);
    L.rms = approach(L.rms, rmsT, dt, rmsT > L.rms ? 0.02 : 0.08);
    L.peak = L.rms > L.peak ? L.rms : Math.max(L.rms, L.peak - dt * 0.6);
    const probT = this.talking ? 0.96 : 0.04;
    L.speechProb = approach(L.speechProb, probT, dt, probT > L.speechProb ? 0.12 : 0.28);
    return L;
  }
}
