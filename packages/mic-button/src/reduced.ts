import { css, mix } from './color';
import { drawGlyph } from './glyph';
import { bodyTones, disc, slashOf } from './paint';
import type { Frame } from './renderer';

/**
 * Reduced-motion rendering shared by every variant: no continuous motion.
 * The level is a ring that fills clockwise with loudness; finalizing is a
 * static dashed ring with three still dots; error is a slashed mic. States
 * still cross-fade (opacity only) rather than cut.
 */
export function drawReduced(ctx: CanvasRenderingContext2D, f: Frame) {
  const { R, pal } = f;
  const a = f.active;
  const tones = bodyTones(f);
  const discR = R * (0.9 - 0.16 * Math.max(a, f.error * 0.5));
  disc(ctx, f, discR, tones);

  const ringR = R * 0.93;
  const lw = Math.max(1.5, R * 0.09);
  if (a > 0.004) {
    ctx.lineCap = 'round';
    ctx.lineWidth = lw;
    // Track
    ctx.strokeStyle = css(pal.fg, (pal.dark ? 0.2 : 0.14) * a);
    ctx.beginPath();
    ctx.arc(0, 0, ringR, 0, Math.PI * 2);
    ctx.stroke();
    // Level fill
    const fill = Math.min(1, f.rms * 1.2) * (0.35 * f.listening + f.speech);
    if (fill > 0.01) {
      ctx.strokeStyle = css(mix(pal.accent, pal.accent2, 0.35));
      ctx.beginPath();
      ctx.arc(0, 0, ringR, -Math.PI / 2, -Math.PI / 2 + fill * Math.PI * 2);
      ctx.stroke();
    }
    // Finalizing: dashed ring, static.
    if (f.finalizing > 0.004) {
      const seg = (Math.PI * 2 * ringR) / 12;
      ctx.setLineDash([seg * 0.45, seg * 0.55]);
      ctx.strokeStyle = css(pal.accent, f.finalizing);
      ctx.beginPath();
      ctx.arc(0, 0, ringR, -Math.PI / 2, Math.PI * 1.5);
      ctx.stroke();
      ctx.setLineDash([]);
    }
  }
  drawGlyph(ctx, 0, 0, discR * 1.06, css(tones.glyph), {
    mic: 1 - f.finalizing,
    dots: f.finalizing,
    still: true,
    slash: slashOf(f) > 0 ? f.error : 0,
    knock: css(tones.mid),
  });
}
