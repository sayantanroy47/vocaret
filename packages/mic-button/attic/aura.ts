// RETIRED: not built, not exported, not referenced by the demo or README. Kept for reference only.
import { css, mix, WHITE, type RGBA } from '../color';
import { drawGlyph } from '../glyph';
import { TAU, wrapAngle } from '../motion';
import { bodyTones, contactShadow, glow, slashOf } from '../paint';
import { MicRenderer, type Frame } from '../renderer';

/** Band order around each layer's silhouette: neighbouring lobes are not neighbouring bands. */
const PERM = [
  [0, 4, 1, 5, 2, 6, 3, 7],
  [3, 7, 0, 5, 1, 6, 2, 4],
  [1, 3, 5, 7, 0, 2, 4, 6],
];
const LAYERS = [
  { amp: 0.5, spin: 0.32, scale: 1.03, wob: 1.3 },
  { amp: 0.38, spin: -0.47, scale: 1.0, wob: 1.0 },
  { amp: 0.17, spin: 0.21, scale: 0.94, wob: 0.6 },
];
const K = 1 / (2 * 0.38 * 0.38);

/**
 * Aura: a soft luminous orb. Three translucent layers, each a smooth closed
 * curve whose radius is a sum of band-driven lobes, drift against each other;
 * it breathes while listening, swells and ripples with the voice, and turns
 * into an orbiting, molten swirl while finalizing.
 */
export class AuraRenderer extends MicRenderer {
  readonly variant = 'aura' as const;
  private xs = new Float32Array(48);
  private ys = new Float32Array(48);
  private n = 48;

  protected layout(S: number) {
    this.n = S < 44 ? 36 : S < 72 ? 44 : 56;
    this.xs = new Float32Array(this.n);
    this.ys = new Float32Array(this.n);
    const w = Math.ceil(S * 1.75);
    return { w, h: w, cx: w / 2, cy: w / 2 };
  }

  /** Build one layer's silhouette into the current path. */
  private blob(ctx: CanvasRenderingContext2D, f: Frame, li: number, base: number, ox: number, oy: number, energy: number, wobble: number) {
    const L = LAYERS[li];
    const perm = PERM[li];
    const n = this.n;
    const b = f.bands;
    const rot = f.t * L.spin;
    const t = f.t;
    for (let i = 0; i < n; i++) {
      const th = (i / n) * TAU;
      let d = 0;
      for (let k = 0; k < 8; k++) {
        const dist = wrapAngle(th - ((k / 8) * TAU + rot));
        d += Math.pow(b[perm[k]], 0.75) * Math.exp(-dist * dist * K);
      }
      const wob = 0.55 * Math.sin(3 * th + t * 0.9 + li * 2.1) + 0.45 * Math.sin(2 * th - t * 0.63 + li);
      const r = base * L.scale * (1 + L.amp * d * energy + 0.022 * L.wob * wob * wobble);
      this.xs[i] = ox + Math.cos(th) * r;
      this.ys[i] = oy + Math.sin(th) * r;
    }
    const xs = this.xs, ys = this.ys;
    ctx.beginPath();
    ctx.moveTo((xs[n - 1] + xs[0]) / 2, (ys[n - 1] + ys[0]) / 2);
    for (let i = 0; i < n; i++) {
      const j = i + 1 < n ? i + 1 : 0;
      ctx.quadraticCurveTo(xs[i], ys[i], (xs[i] + xs[j]) / 2, (ys[i] + ys[j]) / 2);
    }
    ctx.closePath();
  }

  protected draw(ctx: CanvasRenderingContext2D, f: Frame) {
    const { R, pal, t } = f;
    const a = f.active;
    const think = f.finalizing;
    const live = f.live;
    const voice = f.voice;
    const e = f.error;
    ctx.translate(f.shake, 0);

    const pressK = 1 - 0.07 * f.press;
    const breath = Math.sin((t * TAU) / 3.6);
    const pulse = Math.sin((t * TAU) / 0.95);
    const base =
      R * pressK *
      (0.88 + 0.03 * f.hover * f.idle + 0.035 * f.listening * breath + 0.13 * f.rms * live - 0.05 * think + 0.025 * think * pulse);

    const tones = bodyTones(f);
    const hue2 = mix(pal.accent, pal.accent2, 0.55);

    // Halo glow and contact shadow.
    contactShadow(ctx, pal, base, R * 0.14, 1 - 0.7 * a);
    const glowA = a * ((pal.dark ? 0.3 : 0.2) + 0.4 * voice * (0.4 + f.rms) + 0.12 * think) + e * 0.35 * Math.exp(-f.errAge * 2.5);
    glow(ctx, e > 0.5 ? pal.error : hue2, glowA, base * 0.7, R * 1.72);

    // Energy: how much the bands deform the outline. Ambient noise moves it a little while listening.
    const energy = live * (0.3 + 0.7 * voice) * (0.8 + 0.4 * f.peak);
    const wobble = live + 1.6 * think;
    const orbit = R * 0.11 * think;
    const w0 = (t * TAU) / 1.3;
    const w1 = (-t * TAU) / 1.75 + 2;

    // Back layers only exist while active.
    if (a > 0.003) {
      const layerA = a * (1 - 0.6 * e);
      // Soft-edged layers: dense near the core, fading toward the silhouette.
      const soft = (c: RGBA, alpha: number) => {
        const g = ctx.createRadialGradient(0, 0, base * 0.9, 0, 0, base * 1.42);
        g.addColorStop(0, css(c, alpha));
        g.addColorStop(1, css(c, alpha * 0.22));
        return g;
      };
      ctx.fillStyle = soft(pal.accent2, (pal.dark ? 0.62 : 0.55) * layerA);
      this.blob(ctx, f, 0, base, Math.cos(w0) * orbit, Math.sin(w0) * orbit, energy, wobble);
      ctx.fill();
      ctx.fillStyle = soft(mix(pal.accent, pal.accent2, 0.3), (pal.dark ? 0.66 : 0.6) * layerA);
      this.blob(ctx, f, 1, base, Math.cos(w1) * orbit * 0.8, Math.sin(w1) * orbit * 0.8, energy, wobble);
      ctx.fill();
    }

    // Core.
    this.blob(ctx, f, 2, base, 0, 0, energy * a, wobble * a);
    const g = ctx.createRadialGradient(-base * 0.34, -base * 0.42, 0, -base * 0.1, -base * 0.1, base * 1.42);
    g.addColorStop(0, css(tones.hi));
    g.addColorStop(0.5, css(tones.mid));
    g.addColorStop(1, css(tones.lo));
    ctx.fillStyle = g;
    ctx.fill();
    const hair = (pal.dark ? 0.16 : 0.1) * (1 - Math.max(a, e));
    if (hair > 0.004) {
      ctx.strokeStyle = css(pal.fg, hair);
      ctx.lineWidth = 1;
      ctx.stroke();
    }

    // Inner light, clipped to the core.
    ctx.save();
    ctx.clip();
    const inner: RGBA = mix(pal.accent2, WHITE, 0.35);
    glow(ctx, inner, a * (0.18 + 0.5 * voice * (0.35 + f.rms)), 0, base * 0.95, 0, base * 0.42);
    if (think > 0.003) {
      const sa = (t * TAU) / 1.05;
      glow(ctx, WHITE, 0.34 * think, 0, base * 0.62, Math.cos(sa) * base * 0.42, Math.sin(sa) * base * 0.42);
    }
    glow(ctx, WHITE, (pal.dark ? 0.1 : 0.22) + 0.16 * a, 0, base * 0.55, -base * 0.3, -base * 0.48);
    ctx.restore();

    const gpx = R * 0.94 * pressK * (1 + 0.06 * f.peak * voice);
    drawGlyph(ctx, 0, 0, gpx, css(tones.glyph), {
      mic: 1 - think,
      dots: think,
      time: t,
      slash: slashOf(f),
      knock: css(tones.mid),
    });
  }
}
