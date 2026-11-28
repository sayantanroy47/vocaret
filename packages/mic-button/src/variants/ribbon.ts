import { css, mix, WHITE, type RGBA } from '../color';
import { drawGlyph } from '../glyph';
import { clamp, Spring, TAU } from '../motion';
import { bodyTones, glow, roundRect, slashOf } from '../paint';
import { MicRenderer, type Frame } from '../renderer';
import type { MicState, MicVisual } from '../types';
import { createVisuals, Ramp, type VizCtx, type Visual } from '../visuals/index';

const SIDE_POS = [1];
const SIDE_NEG = [-1];
const SIDE_BOTH = [1, -1];

/**
 * Ribbon: the button stretches into a pill while recording and a visual runs
 * inside the pill. Six visuals (strands, bars, line, dots, history, meter) share
 * the pill mechanics. On finalizing the pill springs back to a circle and an arc
 * spinner runs around the disc.
 *
 * Reduced motion keeps the same picture without movement: the pill opens and
 * closes without a spring, the level is a row of segments that only change
 * opacity, and finalizing is a static dashed ring with three still dots.
 *
 * The canvas is sized to what is drawn: a disc while closed, the open pill
 * from the moment it starts to open until it has closed again.
 */
export class RibbonRenderer extends MicRenderer {
  readonly variant = 'ribbon' as const;
  private ext = new Spring(0);
  private extTarget = 0;
  private lastExtent = -1;
  private pad = 8;
  /** The backing store currently covers the open pill. */
  private wide = false;
  private readonly visuals: Record<MicVisual, Visual> = createVisuals();
  private readonly ramp = new Ramp();
  private readonly vz = {} as VizCtx;

  protected layout(S: number) {
    const R = S / 2;
    this.pad = Math.ceil(R * 0.95);
    this.wide = this.targetOpen() > 0 || this.ext.x > 0.002;
    const w = Math.ceil((this.wide ? this.openWidth(S) : S) + this.pad * 2);
    const h = Math.ceil(S + this.pad * 2);
    const cx = this.res.expand === 'center' ? w / 2 : this.growsLeft ? w - this.pad - R : this.pad + R;
    this.lastExtent = -1;
    return { w, h, cx, cy: h / 2 };
  }

  protected busy() {
    return !this.ext.settled(this.extTarget, 5e-4);
  }

  protected onSnap() {
    this.extTarget = this.targetOpen();
    this.ext.snap(this.extTarget);
  }

  setState(s: MicState): void {
    super.setState(s);
    // Grow the backing store before the pill starts to open.
    if (this.res && !this.wide && this.targetOpen() > 0) this.resize();
  }

  protected onTake() {
    for (const v of Object.values(this.visuals)) v.reset();
  }

  protected onSettle() {
    // Shrink back to the disc once the pill has closed.
    if (this.wide && this.targetOpen() === 0 && Math.abs(this.ext.x) < 0.002) this.resize();
  }

  /** Open width in px for diameter S. */
  private openWidth(S: number): number {
    const r = this.res;
    return r.openWidth > 0 ? Math.max(S, r.openWidth) : S * r.stretch;
  }

  private width(f: Frame): number {
    return f.S + (this.openWidth(f.S) - f.S) * clamp(this.ext.x, 0, 1.06);
  }

  private openness(W: number, S: number): number {
    const span = this.openWidth(S) - S;
    return span > 0 ? clamp((W - S) / span) : 0;
  }

  private targetOpen(): number {
    if (!this.res) return 0;
    if (this.res.open === 'always') return 1;
    return this.state === 'listening' || this.state === 'speech' ? 1 : 0;
  }

  /** Corner radius in px for pill height H. */
  private radiusPx(H: number): number {
    return clamp(this.res.radius) * (H / 2);
  }

  /** The accent in effect for this frame, blended between the per-state accents. */
  private accentNow(f: Frame): RGBA {
    const p = f.pal;
    if (!p.stateTint) return p.accent;
    let c = p.accent;
    if (f.listening > 0.001) c = mix(c, p.listening, f.listening);
    if (f.speech > 0.001) c = mix(c, p.speech, f.speech);
    if (f.finalizing > 0.001) c = mix(c, p.finalizing, f.finalizing);
    return c;
  }

  protected draw(ctx: CanvasRenderingContext2D, f: Frame): void {
    const st = this.res;
    const { R, S, pal, dt } = f;
    this.extTarget = this.targetOpen();
    // Reduced motion: the pill is open or closed, never in between.
    if (f.reduced) this.ext.snap(this.extTarget);
    else this.ext.step(this.extTarget, dt, 210, 24);
    this.report(f);
    const a = f.active;
    const think = f.finalizing;
    const live = f.live;
    const voice = f.voice;
    const e = f.error;
    const dir = this.growsLeft ? -1 : 1;
    const centred = st.expand === 'center';
    ctx.translate(f.shake, 0);

    const pressK = 1 - 0.04 * f.press;
    const W = this.width(f);
    const H = S * pressK;
    const open = this.openness(W, S);
    const x0 = centred ? -W / 2 : dir < 0 ? R - W : -R;
    const acc = this.accentNow(f);
    const acc2 = f.flat ? acc : pal.accent2;
    this.ramp.update(acc, acc2);

    this.drawHalo(ctx, f, x0, W, H, acc, a);
    this.drawSurface(ctx, f, x0, W, H, open, acc);

    // Visual inside the pill. The active visual always advances so it is
    // current when the pill opens again; it only paints while visible.
    // Reduced motion shows every visual as the static segment row.
    const vis = Math.max(live, think * 0.6);
    const vz = this.vz;
    this.fillViz(vz, ctx, f, W, H, centred, dir, live, think, vis);
    const visual = f.reduced ? this.visuals.meter : this.visuals[st.visual];
    visual.advance(dt, vz);
    if (vis > 0.003 && vz.len > 0) {
      ctx.save();
      roundRect(ctx, x0, -H / 2, W, H, this.radiusPx(H));
      ctx.clip();
      for (const s of vz.sides) visual.paint(vz, s);
      ctx.restore();
    }

    // Mic disc at the anchored end (or the centre).
    const tones = bodyTones(f, 1);
    const fillA = Math.max(a, e);
    const discR = R * pressK * (0.56 + 0.26 * fillA - 0.1 * think);
    if (fillA > 0.003) {
      if (!f.flat) {
        glow(ctx, mix(acc, acc2, 0.4), (pal.dark ? 0.35 : 0.25) * voice * (0.3 + f.rms) * 2 * st.glow, discR * 0.8, R * 1.45);
      }
      ctx.globalAlpha = fillA;
      if (f.flat) {
        ctx.fillStyle = css(tones.mid);
      } else {
        const g = ctx.createLinearGradient(0, -discR, 0, discR);
        g.addColorStop(0, css(tones.hi));
        g.addColorStop(0.55, css(tones.mid));
        g.addColorStop(1, css(tones.lo));
        ctx.fillStyle = g;
      }
      ctx.beginPath();
      ctx.arc(0, 0, discR, 0, TAU);
      ctx.fill();
      ctx.globalAlpha = 1;
    }

    // Finalizing indicator, revealed as the pill closes (always shown when open='always').
    const spin = think * (st.open === 'always' ? 1 : 1 - open);
    if (spin > 0.003) {
      // Track and arc sit midway between the disc and the surface edge.
      const lw = Math.max(1.5, R * 0.08);
      const rr = (discR + R) / 2;
      ctx.lineWidth = lw;
      ctx.lineCap = 'round';
      ctx.strokeStyle = css(pal.fg, (pal.dark ? 0.18 : 0.12) * spin);
      ctx.beginPath();
      ctx.arc(0, 0, rr, 0, TAU);
      ctx.stroke();
      ctx.strokeStyle = css(acc, spin);
      ctx.beginPath();
      if (f.reduced) {
        // Static: a dashed ring, no rotation.
        const seg = (TAU * rr) / 12;
        ctx.setLineDash([seg * 0.45, seg * 0.55]);
        ctx.arc(0, 0, rr, -Math.PI / 2, Math.PI * 1.5);
        ctx.stroke();
        ctx.setLineDash([]);
      } else {
        const p = f.t / 1.3;
        const sweep = TAU * (0.08 + 0.5 * (0.5 - 0.5 * Math.cos(TAU * p)));
        const start = (f.t * TAU) / 1.05 + TAU * 0.25 * Math.sin(TAU * p);
        ctx.arc(0, 0, rr, start, start + sweep);
        ctx.stroke();
      }
    }

    if (st.icon === 'mic') {
      const glyphCol = mix(pal.fg, pal.onAccent, fillA);
      // Reduced motion: the mic gives way to three still dots while transcribing.
      const dots = f.reduced ? think : 0;
      drawGlyph(ctx, 0, 0, R * 0.94 * pressK * (1 - 0.1 * think), css(glyphCol), {
        mic: 1 - dots,
        dots,
        still: true,
        // Reduced motion: the slash is there at once instead of being drawn in.
        slash: f.reduced ? f.error : slashOf(f),
        knock: css(tones.mid),
      });
    }
  }

  /** Soft glow behind the pill: a radial gradient, or a solid outer ring when flat. */
  private drawHalo(ctx: CanvasRenderingContext2D, f: Frame, x0: number, W: number, H: number, acc: RGBA, a: number) {
    const st = this.res;
    const R = f.R;
    const gA = st.glow * (f.pal.dark ? 0.4 : 0.28) * a;
    if (gA <= 0.003) return;
    const rad = this.radiusPx(H);
    if (f.flat) {
      const lw = Math.max(2, R * 0.2);
      const o = lw / 2 + 1;
      ctx.save();
      ctx.lineWidth = lw;
      ctx.strokeStyle = css(acc, Math.min(1, gA * 1.4));
      roundRect(ctx, x0 - o, -H / 2 - o, W + 2 * o, H + 2 * o, rad + o);
      ctx.stroke();
      ctx.restore();
      return;
    }
    const rx = W / 2 + R * 0.9;
    const ry = H / 2 + R * 0.9;
    ctx.save();
    ctx.translate(x0 + W / 2, 0);
    ctx.scale(rx / ry, 1);
    const g = ctx.createRadialGradient(0, 0, ry * 0.3, 0, 0, ry);
    g.addColorStop(0, css(acc, gA));
    g.addColorStop(1, css(acc, 0));
    ctx.fillStyle = g;
    ctx.beginPath();
    ctx.arc(0, 0, ry, 0, TAU);
    ctx.fill();
    ctx.restore();
  }

  /** Pill surface (drop shadow, fill) and border. */
  private drawSurface(ctx: CanvasRenderingContext2D, f: Frame, x0: number, W: number, H: number, open: number, acc: RGBA) {
    const st = this.res;
    const pal = f.pal;
    const R = f.R;
    const rad = this.radiusPx(H);
    const surfA = clamp(st.surfaceOpacity);
    let surf = pal.dark ? mix(pal.bg, acc, 0.16 * f.active) : mix(pal.bg, acc, 0.08 * f.active);
    // Hover lifts the surface toward the foreground a little; press deepens it.
    const touch = f.forced ? 0 : (pal.dark ? 0.07 : 0.045) * f.hover + (pal.dark ? 0.06 : 0.05) * f.press;
    if (touch > 0.001) surf = mix(surf, pal.fg, touch);
    if (surfA > 0.003) {
      ctx.save();
      if (st.shadow > 0) {
        ctx.shadowColor = css([12, 16, 32, 1], (pal.dark ? 0.5 : 0.16) * (0.45 + 0.55 * open) * st.shadow);
        ctx.shadowBlur = R * (0.25 + 0.35 * open);
        ctx.shadowOffsetY = R * (0.06 + 0.06 * open);
      }
      roundRect(ctx, x0, -H / 2, W, H, rad);
      if (f.flat) {
        ctx.fillStyle = css(surf, surfA);
      } else {
        const g = ctx.createLinearGradient(0, -H / 2, 0, H / 2);
        g.addColorStop(0, css(mix(surf, WHITE, pal.dark ? 0.05 : 0.6), surfA));
        g.addColorStop(1, css(pal.dark ? surf : mix(surf, pal.fg, 0.05), surfA));
        ctx.fillStyle = g;
      }
      ctx.fill();
      ctx.restore();
    }
    const bw = st.borderWidth;
    if (bw > 0) {
      // Default edge: a tint of fg that still holds on a page of the surface's own colour.
      ctx.strokeStyle = pal.border ? css(pal.border) : css(pal.fg, (pal.dark ? 0.2 : 0.15) + 0.08 * f.hover);
      ctx.lineWidth = bw;
      roundRect(ctx, x0 + bw / 2, -H / 2 + bw / 2, W - bw, H - bw, Math.max(0, rad - bw / 2));
      ctx.stroke();
    }
  }

  private fillViz(
    vz: VizCtx,
    ctx: CanvasRenderingContext2D,
    f: Frame,
    W: number,
    H: number,
    centred: boolean,
    dir: number,
    live: number,
    think: number,
    vis: number,
  ) {
    const st = this.res;
    const R = f.R;
    vz.ctx = ctx;
    vz.f = f;
    vz.H = H;
    vz.R = R;
    vz.near = R * 1.02;
    const end = (w: number) => (centred ? w / 2 - H * 0.42 : w - R - H * 0.42);
    vz.far = end(W);
    vz.len = Math.max(0, vz.far - vz.near);
    vz.fullLen = Math.max(0, end(this.openWidth(f.S)) - vz.near);
    vz.sides = centred ? SIDE_BOTH : dir < 0 ? SIDE_NEG : SIDE_POS;
    vz.live = live;
    vz.think = think;
    vz.vis = vis;
    vz.gain = st.gain;
    vz.smoothing = st.smoothing;
    vz.speed = st.speed;
    vz.mirror = st.mirror;
    vz.lineW = st.lineWidth;
    vz.barW = st.barWidth;
    vz.barGap = st.barGap;
    vz.barR = st.barRadius;
    vz.count = st.barCount;
    vz.dark = f.pal.dark;
    vz.flat = f.flat;
    vz.fg = css(f.pal.fg);
    vz.ramp = this.ramp;
  }

  protected drawReduced(ctx: CanvasRenderingContext2D, f: Frame): void {
    // The same picture without movement: draw() branches on f.reduced.
    this.draw(ctx, f);
  }

  private report(f: Frame) {
    const w = this.width(f);
    if (Math.abs(w - this.lastExtent) > 0.25) {
      this.lastExtent = w;
      this.extent(w, this.res.expand === 'center' ? 'center' : this.growsLeft ? 'right' : 'left');
    }
  }
}
