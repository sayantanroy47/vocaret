import { clamp, TAU } from '../motion';
import type { Frame } from '../renderer';
import { HALF, type Visual, type VizCtx } from './common';

const RING = 256;
/** Sample rate of the trace in samples per second (before `speed`). */
const RATE = 90;

/**
 * Line: one continuous oscilloscope-like trace. A ring of samples is pushed
 * at a fixed rate; each sample is a band-weighted sum of eight sinusoids scaled
 * by loudness, so the trace scrolls away from the mic. `lineWidth` sets the
 * thickness and `smoothing` the curve smoothness.
 */
export class Line implements Visual {
  private readonly ring = new Float32Array(RING);
  private readonly px = new Float32Array(RING);
  private readonly py = new Float32Array(RING);
  private readonly ph = new Float64Array(8);
  private head = 0;
  private acc = 0;
  private seed = 0x2545f491;

  reset(): void {
    this.ring.fill(0);
    this.acc = 0;
  }

  advance(dt: number, v: VizCtx): void {
    this.acc += dt * RATE * v.speed;
    let guard = 0;
    while (this.acc >= 1 && guard++ < 16) {
      this.acc -= 1;
      this.push(v.f, v.gain);
    }
  }

  private push(f: Frame, gain: number): void {
    let s = 0;
    let w = 0;
    for (let b = 0; b < 8; b++) {
      const wb = f.bands[b];
      this.ph[b] = (this.ph[b] + (TAU * (3 + 1.1 * b)) / RATE) % TAU;
      s += wb * Math.sin(this.ph[b]);
      w += wb;
    }
    const shape = w > 1e-3 ? s / w : 0;
    this.seed = (Math.imul(this.seed, 1664525) + 1013904223) >>> 0;
    const noise = (this.seed / 4294967296) * 2 - 1;
    const env = clamp(f.rms * gain * 1.3);
    this.head = (this.head + 1) % RING;
    this.ring[this.head] = clamp(env * (shape * 2.0 + noise * 0.06), -1, 1);
  }

  paint(v: VizCtx, side: number): void {
    if (v.len <= 2 || v.vis <= 0.003) return;
    const { ctx } = v;
    const count = Math.max(6, Math.min(RING - 2, Math.round(v.len / 1.4)));
    const hy = v.H * HALF;
    const base = v.mirror ? 0 : hy;
    for (let i = 0; i < count; i++) {
      const s = this.ring[(this.head - i + RING) % RING];
      this.px[i] = side * (v.near + (v.len * i) / (count - 1));
      this.py[i] = v.mirror ? -s * hy : base - Math.abs(s) * 2 * hy;
    }
    ctx.beginPath();
    ctx.moveTo(this.px[0], this.py[0]);
    if (v.smoothing > 0.05) {
      for (let i = 1; i < count - 1; i++) {
        const mx = (this.px[i] + this.px[i + 1]) / 2;
        const my = (this.py[i] + this.py[i + 1]) / 2;
        ctx.quadraticCurveTo(this.px[i], this.py[i], mx, my);
      }
      ctx.lineTo(this.px[count - 1], this.py[count - 1]);
    } else {
      for (let i = 1; i < count; i++) ctx.lineTo(this.px[i], this.py[i]);
    }
    if (v.flat) {
      ctx.strokeStyle = v.ramp.at(0);
    } else {
      const g = ctx.createLinearGradient(side * v.near, 0, side * (v.near + v.len), 0);
      g.addColorStop(0, v.ramp.at(0));
      g.addColorStop(1, v.ramp.at(1));
      ctx.strokeStyle = g;
    }
    ctx.lineWidth = v.lineW;
    ctx.lineJoin = 'round';
    ctx.lineCap = 'round';
    ctx.globalAlpha = v.vis;
    ctx.stroke();
    // Baseline hairline.
    ctx.globalAlpha = 0.18 * v.vis;
    ctx.strokeStyle = v.fg;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(side * v.near, base);
    ctx.lineTo(side * v.far, base);
    ctx.stroke();
    ctx.globalAlpha = 1;
  }
}
