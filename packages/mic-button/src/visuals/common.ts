import { css, mix, type RGBA } from '../color';
import { clamp } from '../motion';
import type { Frame } from '../renderer';

/**
 * Geometry and style for one pill visual, rebuilt in place once per frame.
 * Distances are measured from the mic centre along a side (`sides`), so a
 * visual paints the same code for start/end expansion and for both halves of
 * a centred pill.
 */
export interface VizCtx {
  ctx: CanvasRenderingContext2D;
  f: Frame;
  /** Pill height. */
  H: number;
  R: number;
  /** Inner start of the visual along a side, from the mic centre. */
  near: number;
  /** Outer end of the visual along a side. */
  far: number;
  /** near -> far */
  len: number;
  /** `len` when the pill is fully open. Layouts are fitted to this, so they do not reflow while the pill opens. */
  fullLen: number;
  /** Sides to paint: [1], [-1] or [1, -1]. */
  sides: readonly number[];
  live: number;
  think: number;
  /** Overall visibility of the visual 0..1. */
  vis: number;
  gain: number;
  smoothing: number;
  speed: number;
  mirror: boolean;
  lineW: number;
  barW: number;
  barGap: number;
  barR: number;
  count: number;
  dark: boolean;
  flat: boolean;
  /** Accent (state-blended) and foreground as css strings. */
  fg: string;
  ramp: Ramp;
}

export interface Visual {
  /** Once per frame: step state from levels. */
  advance(dt: number, v: VizCtx): void;
  /** Paint one side of the pill (the caller has clipped to the pill). */
  paint(v: VizCtx, side: number): void;
  /** Forget everything from the previous take (called when a take starts). */
  reset(): void;
}

/**
 * Fit `count` cells of width `w` with gap `gap` into `len`. When they do not
 * fit, fewer cells are drawn (never hairlines): at least `minW` wide, and at
 * least two cells. Returns the count, the cell width and the leading offset
 * that centres the group in `len`.
 */
export function fitCells(len: number, count: number, w: number, gap: number, minW = 1.5): { n: number; w: number; offset: number } {
  let n = Math.max(1, count);
  let cw = w;
  if (n * cw + (n - 1) * gap > len) {
    n = Math.max(1, Math.min(n, Math.floor((len + gap) / (cw + gap))));
    if (n < 2 && count >= 2) {
      n = 2;
      cw = Math.max(minW, (len - gap) / 2);
    }
  }
  const total = n * cw + (n - 1) * gap;
  return { n, w: cw, offset: Math.max(0, (len - total) / 2) };
}

const RAMP_N = 16;

/**
 * Precomputed colour ramp from `a` (near the mic) to `b` (far end). Rebuilt
 * only when the colours change, so painting never formats colours per bar.
 * Flat fill passes the same colour twice.
 */
export class Ramp {
  private readonly last = new Float64Array(8).fill(NaN);
  private readonly stops: string[] = new Array(RAMP_N).fill('');

  update(a: RGBA, b: RGBA): void {
    const L = this.last;
    let changed = false;
    for (let i = 0; i < 4; i++) {
      if (L[i] !== a[i]) {
        L[i] = a[i];
        changed = true;
      }
      if (L[4 + i] !== b[i]) {
        L[4 + i] = b[i];
        changed = true;
      }
    }
    if (!changed) return;
    for (let i = 0; i < RAMP_N; i++) this.stops[i] = css(mix(a, b, i / (RAMP_N - 1)));
  }

  /** Colour at u in 0..1 (0 = near the mic). */
  at(u: number): string {
    return this.stops[Math.round(clamp(u) * (RAMP_N - 1))];
  }
}

/** Fraction of the pill height used by visuals (half-height of the full-scale visual). */
export const HALF = 0.4;
