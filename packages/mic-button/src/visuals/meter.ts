import { roundRect } from '../paint';
import { clamp } from '../motion';
import { fitCells, type Visual, type VizCtx } from './common';

/**
 * Meter: a segmented level meter. Flat blocks light up with loudness and a
 * peak-hold marker lingers at the highest recent `peak`, then falls. Also
 * the reduced-motion presentation of every visual: segments only change
 * opacity, nothing travels, and the (moving) hold marker is left out.
 */
export class Meter implements Visual {
  private hold = 0;

  reset(): void {
    this.hold = 0;
  }

  advance(dt: number, v: VizCtx): void {
    const pk = clamp(v.f.peak * v.gain * 1.2);
    if (pk >= this.hold) this.hold = pk;
    else this.hold = Math.max(pk, this.hold - dt * (0.4 + 0.3 * v.speed));
  }

  paint(v: VizCtx, side: number): void {
    if (v.len <= 2 || v.vis <= 0.003) return;
    const { ctx } = v;
    const gap = v.barGap;
    // Segments are fitted to the open pill (at least 2 px wide) and revealed as it opens.
    const n = fitCells(v.fullLen, v.count, 2, gap, 2).n;
    const segW = Math.max(1, (v.fullLen - (n - 1) * gap) / n);
    const h = v.H * 0.44;
    const y = -h / 2;
    const radius = v.barR * (Math.min(segW, h) / 2);
    const lit = clamp(v.f.rms * v.gain * 1.25) * n;
    const holdIdx = this.hold > 0.02 && !v.f.reduced ? Math.min(n - 1, Math.floor(this.hold * n)) : -1;
    for (let i = 0; i < n; i++) {
      const d0 = v.near + i * (segW + gap);
      if (d0 + segW > v.far + 0.01) break;
      // The peak-hold segment stays lit (a classic hold), slightly softer than the live ones.
      const soft = Math.max(clamp(lit - i), i === holdIdx ? 0.8 : 0);
      const x = side > 0 ? d0 : -(d0 + segW);
      ctx.globalAlpha = v.vis * (0.14 + 0.86 * soft);
      ctx.fillStyle = soft > 0.02 ? v.ramp.at(n > 1 ? i / (n - 1) : 0) : v.fg;
      roundRect(ctx, x, y, segW, h, radius);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
}
