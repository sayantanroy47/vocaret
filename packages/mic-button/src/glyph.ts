/**
 * Microphone glyph, authored on a 24x24 grid, optically centred.
 * Capsule is filled; yoke, stem and base are stroked with round caps.
 */
export const MIC_GLYPH = {
  viewBox: '0 0 24 24',
  capsule: 'M12 3.25a3.25 3.25 0 0 0-3.25 3.25v5.25a3.25 3.25 0 0 0 6.5 0V6.5A3.25 3.25 0 0 0 12 3.25Z',
  yoke: 'M6.25 11.25a5.75 5.75 0 0 0 11.5 0',
  stem: 'M12 17v3.5',
  base: 'M9 20.5h6',
  slash: 'M4.75 4.25 19.25 19.75',
} as const;

/** The same glyph as a standalone SVG string (for hosts that want it in markup). */
export const MIC_GLYPH_SVG =
  `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="round" aria-hidden="true">` +
  `<path d="${MIC_GLYPH.capsule}" fill="currentColor" stroke="none"/>` +
  `<path d="${MIC_GLYPH.yoke}"/><path d="${MIC_GLYPH.stem}"/><path d="${MIC_GLYPH.base}"/></svg>`;

let paths: { capsule: Path2D; strokes: Path2D } | null = null;
function getPaths() {
  if (!paths) {
    const strokes = new Path2D(MIC_GLYPH.yoke);
    strokes.addPath(new Path2D(MIC_GLYPH.stem));
    strokes.addPath(new Path2D(MIC_GLYPH.base));
    paths = { capsule: new Path2D(MIC_GLYPH.capsule), strokes };
  }
  return paths;
}

export interface GlyphOptions {
  /** Opacity of the microphone (0 hides it). */
  mic?: number;
  /** 0..1 progress of the error slash being drawn. */
  slash?: number;
  /** Opacity of the three "working" dots that replace the mic. */
  dots?: number;
  /** Seconds, drives the dots wave. */
  time?: number;
  /** Colour under the glyph, used to cut a gap around the slash. */
  knock?: string;
  /** Freeze the dots (reduced motion). */
  still?: boolean;
}

/** Draw the glyph centred at (x, y) in a box `px` CSS px wide. */
export function drawGlyph(ctx: CanvasRenderingContext2D, x: number, y: number, px: number, color: string, o: GlyphOptions = {}) {
  const mic = o.mic ?? 1;
  const slash = o.slash ?? 0;
  const dots = o.dots ?? 0;
  const s = px / 24;
  // Keep strokes at least ~1.15 device-independent px at tiny sizes.
  const lw = Math.max(1.75, 1.15 / s);
  ctx.save();
  ctx.translate(x, y);
  ctx.scale(s, s);
  ctx.translate(-12, -12);
  ctx.lineCap = 'round';
  ctx.lineJoin = 'round';
  const ga = ctx.globalAlpha;
  if (mic > 0.001) {
    const p = getPaths();
    ctx.globalAlpha = ga * mic;
    ctx.fillStyle = color;
    ctx.strokeStyle = color;
    ctx.lineWidth = lw;
    ctx.fill(p.capsule);
    ctx.stroke(p.strokes);
    if (slash > 0.001) {
      const k = slash < 1 ? slash : 1;
      const x0 = 4.75, y0 = 4.25, x1 = 19.25, y1 = 19.75;
      const ex = x0 + (x1 - x0) * k, ey = y0 + (y1 - y0) * k;
      if (o.knock) {
        ctx.strokeStyle = o.knock;
        ctx.lineWidth = lw + 2.75;
        ctx.beginPath();
        ctx.moveTo(x0, y0);
        ctx.lineTo(ex, ey);
        ctx.stroke();
      }
      ctx.strokeStyle = color;
      ctx.lineWidth = lw;
      ctx.beginPath();
      ctx.moveTo(x0, y0);
      ctx.lineTo(ex, ey);
      ctx.stroke();
    }
  }
  if (dots > 0.001) {
    const t = o.time ?? 0;
    const r = Math.max(1.55, 0.9 / s);
    ctx.fillStyle = color;
    for (let i = 0; i < 3; i++) {
      const ph = o.still ? 0 : Math.sin((t / 0.95 - i * 0.16) * Math.PI * 2);
      const lift = o.still ? 0 : Math.max(0, ph) * 2.2;
      ctx.globalAlpha = ga * dots * (0.55 + 0.45 * (o.still ? 1 : 0.5 + 0.5 * ph));
      ctx.beginPath();
      ctx.arc(7 + i * 5, 12 - lift, r, 0, Math.PI * 2);
      ctx.fill();
    }
  }
  ctx.restore();
}
