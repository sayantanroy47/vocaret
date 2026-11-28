import { clamp, TAU } from '../motion';
import { HALF, type Visual, type VizCtx } from './common';

const WAVES = [
  { from: 0, to: 2, cycles: 1.15, speed: 2.1, k2: 1.83 },
  { from: 2, to: 4, cycles: 1.9, speed: 2.9, k2: 1.61 },
  { from: 4, to: 7, cycles: 3.0, speed: 3.9, k2: 1.47 },
];

/**
 * Strands: three flowing layers (low, mid and high bands) as twisting filled
 * ribbons. The default look of the ribbon, unchanged.
 */
export class Strands implements Visual {
  private readonly phase = new Float64Array(3);
  private readonly amp = new Float64Array(3);
  private readonly ys = new Float32Array(65);

  reset(): void {
    this.amp.fill(0);
  }

  advance(dt: number, v: VizCtx): void {
    const f = v.f;
    for (let l = 0; l < 3; l++) {
      const wv = WAVES[l];
      this.phase[l] += dt * wv.speed * v.speed * (0.65 + 0.9 * f.rms);
      let lv = 0;
      for (let b = wv.from; b <= wv.to; b++) lv += f.bands[b];
      lv /= wv.to - wv.from + 1;
      this.amp[l] = v.H * HALF * 0.9 * (0.05 + 0.95 * clamp(lv * 1.5 * v.gain * (0.45 + 0.55 * f.voice))) * v.live * (1 - v.think);
    }
  }

  paint(v: VizCtx, side: number): void {
    if (v.len <= 2 || v.vis <= 0.003) return;
    const { ctx, near, len } = v;
    const n = Math.max(16, Math.min(64, Math.round(len / 2.4)));
    const vv = clamp(len / (v.R * 1.4)) * v.vis;
    // Centre hairline.
    ctx.globalAlpha = 0.28 * vv;
    ctx.strokeStyle = v.ramp.at(0);
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(side * near, 0);
    ctx.lineTo(side * v.far, 0);
    ctx.stroke();
    if (v.dark) ctx.globalCompositeOperation = 'lighter';
    const cols = [v.ramp.at(0), v.ramp.at(1), v.ramp.at(0.5)];
    for (let l = 0; l < 3; l++) {
      const wv = WAVES[l];
      const ph = this.phase[l];
      const amp = this.amp[l];
      for (let i = 0; i <= n; i++) {
        const u = i / n;
        const env = Math.pow(Math.sin(Math.PI * u), 1.35);
        this.ys[i] = amp * env * (0.72 * Math.sin(TAU * wv.cycles * u - ph) + 0.28 * Math.sin(TAU * wv.cycles * wv.k2 * u - ph * 1.37 + l));
      }
      // Filled lens between the strand and its mirror.
      ctx.beginPath();
      for (let i = 0; i <= n; i++) {
        const x = side * (near + (len * i) / n);
        if (i === 0) ctx.moveTo(x, this.ys[i]);
        else ctx.lineTo(x, this.ys[i]);
      }
      for (let i = n; i >= 0; i--) ctx.lineTo(side * (near + (len * i) / n), -this.ys[i] * 0.82);
      ctx.closePath();
      ctx.globalAlpha = (v.dark ? 0.34 : 0.26) * vv;
      ctx.fillStyle = cols[l];
      ctx.fill();
      // Bright strand edge.
      ctx.beginPath();
      for (let i = 0; i <= n; i++) {
        const x = side * (near + (len * i) / n);
        if (i === 0) ctx.moveTo(x, this.ys[i]);
        else ctx.lineTo(x, this.ys[i]);
      }
      ctx.globalAlpha = 0.9 * vv;
      ctx.strokeStyle = cols[l];
      ctx.lineWidth = Math.max(1, v.R * 0.07);
      ctx.lineJoin = 'round';
      ctx.stroke();
    }
    ctx.globalCompositeOperation = 'source-over';
    ctx.globalAlpha = 1;
  }
}
