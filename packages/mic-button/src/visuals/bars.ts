import { roundRect } from '../paint';
import { clamp, sampleBands } from '../motion';
import { HALF, fitCells, type Visual, type VizCtx } from './common';

const MAX_BARS = 48;

/**
 * Bars: rounded vertical bars on the midline, driven by the eight bands
 * interpolated (Catmull-Rom) to the bar count. When `bar-count` bars do not
 * fit the open pill, fewer bars are drawn at their own width (they are never
 * squeezed to hairlines); the group is centred between the mic and the end.
 */
export class Bars implements Visual {
  private readonly h = new Float64Array(MAX_BARS);

  private fit(v: VizCtx) {
    return fitCells(v.fullLen, Math.min(MAX_BARS, v.count), v.barW, v.barGap);
  }

  reset(): void {
    this.h.fill(0);
  }

  advance(dt: number, v: VizCtx): void {
    const bands = v.f.bands;
    const n = this.fit(v).n;
    const up = 0.02 + 0.08 * v.smoothing;
    const down = 0.05 + 0.28 * v.smoothing;
    for (let i = 0; i < n; i++) {
      const p = n > 1 ? (i / (n - 1)) * 7 : 3.5;
      // Square root lifts quiet bands so the shape reads at speech levels.
      const target = clamp(Math.sqrt(sampleBands(bands, p)) * v.gain * 1.1);
      const tau = target > this.h[i] ? up : down;
      this.h[i] += (target - this.h[i]) * (1 - Math.exp(-dt / tau));
    }
  }

  paint(v: VizCtx, side: number): void {
    if (v.len <= 1 || v.vis <= 0.003) return;
    const { ctx } = v;
    const { n, w: bw, offset } = this.fit(v);
    const gap = v.barGap;
    const hmax = v.H * HALF;
    const radius = (v.barR * bw) / 2;
    ctx.globalAlpha = 0.95 * v.vis;
    for (let i = 0; i < n; i++) {
      const d0 = v.near + offset + i * (bw + gap);
      const d1 = d0 + bw;
      if (d1 > v.far + 0.01) break;
      const val = this.h[i];
      let y: number;
      let hgt: number;
      if (v.mirror) {
        const hh = Math.max(bw / 2, val * hmax);
        y = -hh;
        hgt = hh * 2;
      } else {
        hgt = Math.max(bw, val * 2 * hmax);
        y = hmax - hgt;
      }
      const x = side > 0 ? d0 : -d1;
      ctx.fillStyle = v.ramp.at(n > 1 ? i / (n - 1) : 0);
      roundRect(ctx, x, y, bw, hgt, radius);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
}
