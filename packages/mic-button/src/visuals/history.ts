import { roundRect } from '../paint';
import { clamp } from '../motion';
import { HALF, type Visual, type VizCtx } from './common';

const CAP = 256;
const SCROLL = 36;

/**
 * History: a voice-memo style scrolling loudness history. A new column enters
 * at the mic side with the current loudness and scrolls away, fading out.
 */
export class History implements Visual {
  private readonly cols = new Float32Array(CAP);
  private head = 0;
  /** Pixels travelled since the newest column was pushed. */
  private acc = 0;

  reset(): void {
    this.cols.fill(0);
    this.acc = 0;
  }

  advance(dt: number, v: VizCtx): void {
    const step = v.barW + v.barGap;
    this.acc += dt * SCROLL * v.speed;
    const val = clamp(v.f.rms * v.gain * 1.5);
    let guard = 0;
    while (this.acc >= step && guard++ < 16) {
      this.acc -= step;
      this.head = (this.head + 1) % CAP;
      this.cols[this.head] = val;
    }
  }

  paint(v: VizCtx, side: number): void {
    if (v.len <= 2 || v.vis <= 0.003) return;
    const { ctx } = v;
    const step = v.barW + v.barGap;
    const w = v.barW;
    const hmax = v.H * HALF;
    const radius = (v.barR * w) / 2;
    for (let j = 0; j < CAP - 1; j++) {
      const d0 = v.near + j * step + this.acc;
      if (d0 + w > v.far) break;
      const u = clamp((d0 - v.near) / v.len);
      const val = this.cols[(this.head - j + CAP) % CAP];
      let y: number;
      let hgt: number;
      if (v.mirror) {
        const hh = Math.max(w / 2, val * hmax);
        y = -hh;
        hgt = hh * 2;
      } else {
        hgt = Math.max(w, val * 2 * hmax);
        y = hmax - hgt;
      }
      const x = side > 0 ? d0 : -(d0 + w);
      ctx.globalAlpha = v.vis * Math.pow(1 - u, 1.1);
      ctx.fillStyle = v.ramp.at(u);
      roundRect(ctx, x, y, w, hgt, radius);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }
}
