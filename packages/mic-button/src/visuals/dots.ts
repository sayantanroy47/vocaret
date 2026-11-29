import { clamp, TAU } from '../motion';
import type { Visual, VizCtx } from './common';

const MAX = 192;
const TRAVEL = 34;

/**
 * Dots: a row of dots emitted at the mic and carried away from it. Each dot's
 * size and opacity are set by the loudness when it was emitted, so the row
 * reads as a trail of sound leaving the mic. Centred row when mirrored,
 * bottom row otherwise.
 */
export class Dots implements Visual {
  private readonly d = new Float32Array(MAX);
  private readonly r = new Float32Array(MAX);
  private readonly a = new Float32Array(MAX);
  private readonly s = new Int8Array(MAX);
  private n = 0;
  private readonly acc = new Float64Array(2);

  reset(): void {
    this.n = 0;
    this.acc.fill(0);
  }

  advance(dt: number, v: VizCtx): void {
    const step = dt * TRAVEL * v.speed;
    // Move outwards and drop dots that left the pill.
    let w = 0;
    for (let i = 0; i < this.n; i++) {
      const d = this.d[i] + step;
      if (d > v.far) continue;
      this.d[w] = d;
      this.r[w] = this.r[i];
      this.a[w] = this.a[i];
      this.s[w] = this.s[i];
      w++;
    }
    this.n = w;
    if (v.len <= 2) return;

    const spacing = Math.max(v.barW + v.barGap, v.len / Math.max(1, v.count));
    const level = clamp(v.f.rms * v.gain * 1.6);
    const rMax = clamp(v.barW * 1.15, 1.6, v.H * 0.2);
    const radius = 0.9 + (rMax - 0.9) * level;
    const alpha = 0.3 + 0.7 * level;
    for (const side of v.sides) {
      const idx = side > 0 ? 0 : 1;
      this.acc[idx] += step;
      let guard = 0;
      while (this.acc[idx] >= spacing && guard++ < 8) {
        this.acc[idx] -= spacing;
        if (this.n < MAX) {
          this.d[this.n] = v.near;
          this.r[this.n] = radius;
          this.a[this.n] = alpha;
          this.s[this.n] = side;
          this.n++;
        }
      }
    }
  }

  paint(v: VizCtx, side: number): void {
    if (v.len <= 2 || v.vis <= 0.003) return;
    const { ctx } = v;
    const y = v.mirror ? 0 : v.H * 0.22;
    for (let i = 0; i < this.n; i++) {
      if (this.s[i] !== side) continue;
      const u = clamp((this.d[i] - v.near) / v.len);
      ctx.globalAlpha = v.vis * this.a[i] * Math.pow(1 - u, 0.8);
      ctx.fillStyle = v.ramp.at(u);
      ctx.beginPath();
      ctx.arc(side * this.d[i], y, this.r[i], 0, TAU);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
}
