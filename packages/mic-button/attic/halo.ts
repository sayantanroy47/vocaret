// RETIRED: not built, not exported, not referenced by the demo or README. Kept for reference only.
import { css, mix } from '../color';
import { drawGlyph } from '../glyph';
import { sampleBands, smooth, TAU, wrapAngle } from '../motion';
import { bodyTones, contactShadow, disc, glow, slashOf } from '../paint';
import { MicRenderer, type Frame } from '../renderer';

/**
 * Halo: a crisp instrument. The mic sits on a disc ringed by radial bars,
 * mirrored left/right with low bands at the top, each with a peak-hold tick.
 * Listening shows a quiet ring of dots; finalizing turns the dots into a
 * rotating comet sweep; error fires a single expanding pulse.
 */
export class HaloRenderer extends MicRenderer {
  readonly variant = 'halo' as const;
  private count = 32;
  private barW = 1.5;
  private hold = new Float32Array(32);
  private holdT = new Float32Array(32);
  private cos = new Float32Array(32);
  private sin = new Float32Array(32);
  private pos = new Float32Array(32);

  protected layout(S: number) {
    const R = S / 2;
    const rin = R * 0.8;
    const spacing = 2.7 + R * 0.065;
    const n = Math.max(16, Math.round((TAU * rin) / spacing / 4) * 4);
    this.count = n;
    this.barW = Math.max(1, Math.min(spacing * 0.46, R * 0.08));
    this.hold = new Float32Array(n);
    this.holdT = new Float32Array(n);
    this.cos = new Float32Array(n);
    this.sin = new Float32Array(n);
    this.pos = new Float32Array(n);
    for (let j = 0; j < n; j++) {
      const th = -Math.PI / 2 + (j / n) * TAU;
      this.cos[j] = Math.cos(th);
      this.sin[j] = Math.sin(th);
      // 0 at top, 1 at bottom, mirrored: band 0 (low) at the top.
      this.pos[j] = (Math.abs(wrapAngle(th + Math.PI / 2)) / Math.PI) * 7;
    }
    const w = Math.ceil(S * 1.64);
    return { w, h: w, cx: w / 2, cy: w / 2 };
  }

  protected busy() {
    for (let j = 0; j < this.count; j++) if (this.hold[j] > 0.002) return true;
    return false;
  }

  protected draw(ctx: CanvasRenderingContext2D, f: Frame) {
    const { R, pal, t, dt } = f;
    const a = f.active;
    const think = f.finalizing;
    const ring = f.live;
    const voice = f.voice;
    const e = f.error;
    ctx.translate(f.shake, 0);

    const pressK = 1 - 0.06 * f.press;
    const discR = R * pressK * (0.9 - 0.18 * a + 0.02 * f.hover * f.idle);
    const tones = bodyTones(f);
    const n = this.count;
    const rin = R * 0.8;
    const bw = this.barW;

    contactShadow(ctx, pal, discR, R * 0.12, 1 - 0.8 * a);

    // Hover affordance in idle: a faint outer ring.
    const hoverRing = f.hover * f.idle * (1 - f.disabled);
    if (hoverRing > 0.004) {
      ctx.strokeStyle = css(pal.accent, 0.35 * hoverRing);
      ctx.lineWidth = Math.max(1, R * 0.05);
      ctx.beginPath();
      ctx.arc(0, 0, R * (0.97 + 0.02 * hoverRing), 0, TAU);
      ctx.stroke();
    }

    // Faint bloom behind the ring while speaking.
    glow(ctx, mix(pal.accent, pal.accent2, 0.5), (pal.dark ? 0.22 : 0.12) * voice * (0.3 + f.rms), rin * 0.8, R * 1.55);

    // Spectrum bars.
    if (ring > 0.003) {
      ctx.lineCap = 'round';
      ctx.lineWidth = bw;
      const g = ctx.createLinearGradient(0, -R * 1.25, 0, R * 1.25);
      g.addColorStop(0, css(pal.accent2));
      g.addColorStop(1, css(pal.accent));
      ctx.strokeStyle = g;
      ctx.globalAlpha = ring * (1 - think) * (0.5 + 0.5 * Math.max(voice, f.rms));
      ctx.beginPath();
      const gain = 0.55 + 0.45 * voice;
      for (let j = 0; j < n; j++) {
        let v = sampleBands(f.bands, this.pos[j]) * gain;
        v = Math.pow(v, 0.85) * (1 + 0.08 * Math.sin(t * 11 + j * 2.3) * voice);
        if (v > 1) v = 1;
        const len = R * (0.035 + 0.38 * v * ring);
        const c = this.cos[j], s = this.sin[j];
        ctx.moveTo(c * rin, s * rin);
        ctx.lineTo(c * (rin + len), s * (rin + len));
        // Peak hold: hold ~450 ms, then fall.
        if (v >= this.hold[j]) {
          this.hold[j] = v;
          this.holdT[j] = 0.45;
        } else if (this.holdT[j] > 0) this.holdT[j] -= dt;
        else this.hold[j] = Math.max(0, this.hold[j] - dt * 0.75);
      }
      ctx.stroke();

      // Peak ticks.
      const tickA = ring * (1 - think) * (0.25 + 0.75 * f.speech);
      if (tickA > 0.01) {
        ctx.globalAlpha = tickA;
        ctx.fillStyle = css(mix(pal.fg, pal.accent2, 0.35));
        ctx.beginPath();
        const tr = bw * 0.52;
        for (let j = 0; j < n; j++) {
          const h = this.hold[j];
          if (h < 0.1) continue;
          const r = rin + R * (0.035 + 0.38 * h) + bw * 1.7;
          const x = this.cos[j] * r, y = this.sin[j] * r;
          ctx.moveTo(x + tr, y);
          ctx.arc(x, y, tr, 0, TAU);
        }
        ctx.fill();
      }
      ctx.globalAlpha = 1;
    } else {
      // Let held peaks drain while not recording so the loop can settle.
      for (let j = 0; j < n; j++) this.hold[j] = Math.max(0, this.hold[j] - dt * 2);
    }

    // Finalizing: the dots become a rotating comet.
    if (think > 0.003) {
      const head = -Math.PI / 2 + (t * TAU) / 0.9;
      const rr = rin + R * 0.05;
      ctx.strokeStyle = css(pal.fg, (pal.dark ? 0.14 : 0.1) * think);
      ctx.lineWidth = Math.max(1, bw * 0.45);
      ctx.beginPath();
      ctx.arc(0, 0, rr, 0, TAU);
      ctx.stroke();
      for (let j = 0; j < n; j++) {
        const th = -Math.PI / 2 + (j / n) * TAU;
        let d = (head - th) % TAU;
        if (d < 0) d += TAU;
        const k = Math.exp(-d * 1.5);
        ctx.globalAlpha = think * (0.12 + 0.88 * k);
        ctx.fillStyle = css(mix(pal.accent, pal.accent2, k));
        ctx.beginPath();
        ctx.arc(this.cos[j] * rr, this.sin[j] * rr, bw * 0.55 * (1 + 0.75 * k), 0, TAU);
        ctx.fill();
      }
      ctx.globalAlpha = 1;
    }

    // Error: one expanding pulse.
    if (e > 0.003 && f.errAge < 0.8) {
      const k = smooth(f.errAge / 0.7);
      ctx.strokeStyle = css(pal.error, 0.7 * (1 - k) * e);
      ctx.lineWidth = Math.max(1, R * 0.1 * (1 - k));
      ctx.beginPath();
      ctx.arc(0, 0, R * (0.84 + 0.42 * k), 0, TAU);
      ctx.stroke();
    }

    disc(ctx, f, discR, tones);
    drawGlyph(ctx, 0, 0, discR * 1.06, css(tones.glyph), {
      mic: 1,
      slash: slashOf(f),
      knock: css(tones.mid),
    });
  }
}
