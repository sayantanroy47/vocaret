import { BLACK, css, mix, WHITE, type RGBA } from './color';
import type { Frame } from './renderer';

/** Button body colours (top highlight, middle, bottom shade) for the current blend of states. */
export function bodyTones(f: Frame, activeAmt = f.active): { hi: RGBA; mid: RGBA; lo: RGBA; glyph: RGBA } {
  const p = f.pal;
  const idleHi = p.dark ? mix(p.bg, WHITE, 0.07) : mix(p.bg, WHITE, 0.75);
  const idleLo = p.dark ? mix(p.bg, BLACK, 0.18) : mix(p.bg, p.fg, 0.07);
  const accHi = mix(p.accent, WHITE, p.dark ? 0.28 : 0.32);
  const accLo = mix(p.accent, BLACK, p.dark ? 0.3 : 0.22);
  const errHi = mix(p.error, WHITE, 0.25);
  const errLo = mix(p.error, BLACK, 0.22);
  const e = f.error;
  const a = activeAmt;
  return {
    hi: mix(mix(idleHi, accHi, a), errHi, e),
    mid: mix(mix(p.bg, p.accent, a), p.error, e),
    lo: mix(mix(idleLo, accLo, a), errLo, e),
    glyph: mix(p.fg, p.onAccent, Math.max(a, e)),
  };
}

/** Radial glow disc from r0 (full) to r1 (transparent). Gradient: callers skip it when flat. */
export function glow(ctx: CanvasRenderingContext2D, color: RGBA, alpha: number, r0: number, r1: number, x = 0, y = 0) {
  if (alpha <= 0.002) return;
  const g = ctx.createRadialGradient(x, y, r0, x, y, r1);
  g.addColorStop(0, css(color, alpha));
  g.addColorStop(0.45, css(color, alpha * 0.4));
  g.addColorStop(1, css(color, 0));
  ctx.fillStyle = g;
  ctx.beginPath();
  ctx.arc(x, y, r1, 0, Math.PI * 2);
  ctx.fill();
}

/**
 * Disc with a vertical tonal gradient and a hairline top light. When the
 * frame is flat the disc is one solid tone and the top light is skipped.
 */
export function disc(ctx: CanvasRenderingContext2D, f: Frame, r: number, tones: { hi: RGBA; mid: RGBA; lo: RGBA }, rimIdle = 1) {
  if (f.flat) {
    ctx.fillStyle = css(tones.mid);
  } else {
    const g = ctx.createLinearGradient(0, -r, 0, r);
    g.addColorStop(0, css(tones.hi));
    g.addColorStop(0.5, css(tones.mid));
    g.addColorStop(1, css(tones.lo));
    ctx.fillStyle = g;
  }
  ctx.beginPath();
  ctx.arc(0, 0, r, 0, Math.PI * 2);
  ctx.fill();
  if (!f.flat) {
    const lw = Math.max(1, r * 0.05);
    const lg = ctx.createLinearGradient(0, -r, 0, r * 0.2);
    const light = f.pal.dark ? 0.16 : 0.55;
    lg.addColorStop(0, css(WHITE, light * (0.5 + 0.5 * Math.max(f.active, f.error))));
    lg.addColorStop(1, css(WHITE, 0));
    ctx.strokeStyle = lg;
    ctx.lineWidth = lw;
    ctx.beginPath();
    ctx.arc(0, 0, r - lw / 2, 0, Math.PI * 2);
    ctx.stroke();
  }
  // Idle hairline so the button holds its edge on matching surfaces.
  const hair = (f.pal.dark ? 0.16 : 0.1) * rimIdle * (1 - Math.max(f.active, f.error));
  if (hair > 0.004) {
    ctx.strokeStyle = css(f.pal.fg, hair);
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.arc(0, 0, r - 0.5, 0, Math.PI * 2);
    ctx.stroke();
  }
}

/** Slash progress for the error glyph: drawn in over ~280 ms, retracts as the error fades. */
export const slashOf = (f: Frame) => f.error * Math.min(1, f.errAge / 0.28);

/** Rounded-rect path for any radius (up to min(w, h) / 2). With begin false it appends to the current path. */
export function roundRect(ctx: CanvasRenderingContext2D, x: number, y: number, w: number, h: number, r: number, begin = true) {
  const rr = Math.max(0, Math.min(r, w / 2, h / 2));
  if (begin) ctx.beginPath();
  const PI = Math.PI;
  ctx.moveTo(x + rr, y);
  ctx.lineTo(x + w - rr, y);
  ctx.arc(x + w - rr, y + rr, rr, -PI / 2, 0);
  ctx.lineTo(x + w, y + h - rr);
  ctx.arc(x + w - rr, y + h - rr, rr, 0, PI / 2);
  ctx.lineTo(x + rr, y + h);
  ctx.arc(x + rr, y + h - rr, rr, PI / 2, PI);
  ctx.lineTo(x, y + rr);
  ctx.arc(x + rr, y + rr, rr, PI, (PI * 3) / 2);
  ctx.closePath();
}
