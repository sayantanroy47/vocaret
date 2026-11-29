import { describe, expect, it } from 'vitest';
import { css, parseColor } from '../src/color';
import type { Frame } from '../src/renderer';
import { MIC_VISUALS } from '../src/types';
import { fitCells } from '../src/visuals/common';
import { Ramp, createVisuals, type VizCtx } from '../src/visuals/index';

/** A 2D context stand-in that records path geometry (the visuals only build paths and fill/stroke). */
function recorder() {
  const ys: number[] = [];
  let moves = 0;
  let alpha = 0;
  const g = { addColorStop() {} };
  const ctx = {
    globalAlpha: 1,
    globalCompositeOperation: 'source-over',
    fillStyle: '',
    strokeStyle: '',
    lineWidth: 1,
    lineJoin: 'round',
    lineCap: 'round',
    beginPath() {},
    closePath() {},
    fill() {
      alpha += ctx.globalAlpha;
    },
    stroke() {},
    moveTo(_x: number, y: number) {
      moves++;
      ys.push(y);
    },
    lineTo(_x: number, y: number) {
      ys.push(y);
    },
    quadraticCurveTo(_cx: number, cy: number, _x: number, y: number) {
      ys.push(cy, y);
    },
    arc(_x: number, y: number, r: number) {
      ys.push(y - r, y + r);
    },
    createLinearGradient: () => g,
  };
  return { ctx: ctx as unknown as CanvasRenderingContext2D, ys, moves: () => moves, alpha: () => alpha };
}

function frame(level: number): Frame {
  const bands = new Float32Array(8).fill(level);
  return {
    t: 0, dt: 1 / 60, S: 40, R: 20, pal: null as never, flat: false, forced: false, reduced: false,
    idle: 0, listening: 0, speech: 1, finalizing: 0, error: 0, disabled: 0, active: 1, live: 1, voice: level,
    hover: 0, press: 0, errAge: 99, shake: 0, rms: level, peak: level, prob: 1, bands,
  };
}

function viz(ctx: CanvasRenderingContext2D, f: Frame): VizCtx {
  const ramp = new Ramp();
  ramp.update([75, 85, 242, 1], [22, 180, 210, 1]);
  return {
    ctx, f, H: 40, R: 20, near: 20.4, far: 86, len: 65.6, fullLen: 65.6, sides: [1], live: 1, think: 0, vis: 1,
    gain: 1, smoothing: 0.5, speed: 1, mirror: true, lineW: 1.5, barW: 3, barGap: 2, barR: 1, count: 12,
    dark: false, flat: false, fg: '#353b4a', ramp,
  };
}

/** Run a visual for `seconds` at a level, then measure what one paint draws. */
function ink(name: (typeof MIC_VISUALS)[number], opts: { loudFirst: boolean; reset: boolean }) {
  const vis = createVisuals()[name];
  const rec = recorder();
  if (opts.loudFirst) {
    const loud = viz(rec.ctx, frame(0.9));
    for (let i = 0; i < 120; i++) vis.advance(1 / 60, loud);
  }
  if (opts.reset) vis.reset();
  const quiet = viz(rec.ctx, frame(0));
  vis.advance(1 / 60, quiet);
  const r2 = recorder();
  quiet.ctx = r2.ctx;
  vis.paint(quiet, 1);
  // Strands keep their phase across takes (only the amplitude is level-driven), so heights are rounded.
  const height = r2.ys.reduce((m, y) => Math.max(m, Math.abs(y)), 0);
  return { height: name === 'strands' ? Math.round(height) : height, shapes: r2.moves(), alpha: Math.round(r2.alpha() * 1000) / 1000 };
}

describe('visual buffers between takes', () => {
  // Without reset() these keep the previous take: tall history columns and line
  // samples, the meter's peak hold, the bars' heights, the dots in flight.
  for (const name of MIC_VISUALS) {
    it(`${name}: a reset visual draws a silent take like a fresh one`, () => {
      const fresh = ink(name, { loudFirst: false, reset: false });
      const reset = ink(name, { loudFirst: true, reset: true });
      expect(reset).toEqual(fresh);
    });
  }

  it('the measurement sees the previous take when not reset', () => {
    for (const name of ['history', 'line', 'bars', 'meter', 'dots'] as const) {
      const stale = ink(name, { loudFirst: true, reset: false });
      const fresh = ink(name, { loudFirst: false, reset: false });
      expect(stale, name).not.toEqual(fresh);
    }
  });
});

describe('fitCells', () => {
  it('keeps the requested cells when they fit, centred', () => {
    expect(fitCells(70, 12, 3, 2)).toEqual({ n: 12, w: 3, offset: (70 - 58) / 2 });
  });

  it('draws fewer cells at full width instead of hairlines', () => {
    const r = fitCells(25, 12, 3, 2);
    expect(r.w).toBe(3);
    expect(r.n).toBe(5);
    expect(r.n * r.w + (r.n - 1) * 2).toBeLessThanOrEqual(25);
  });

  it('keeps at least two cells, narrowing them down to the minimum', () => {
    const r = fitCells(6, 7, 2.5, 2);
    expect(r.n).toBe(2);
    expect(r.w).toBe(2);
  });
});

describe('parseColor', () => {
  it('reads computed rgb()/rgba() strings without a canvas', () => {
    expect(parseColor('rgb(255, 0, 0)')).toEqual([255, 0, 0, 1]);
    expect(parseColor('rgba(0, 128, 0, 0.5)')).toEqual([0, 128, 0, 0.5]);
    expect(parseColor('rgb(1 2 3 / 25%)')).toEqual([1, 2, 3, 0.25]);
    expect(parseColor('#0a0b0c')).toEqual([10, 11, 12, 1]);
  });

  it('resolves through the given resolver and rejects what it rejects', () => {
    const seen: string[] = [];
    const resolve = (v: string) => (seen.push(v), v === 'var(--brand)' ? 'rgb(9, 8, 7)' : null);
    expect(parseColor('var(--brand)', resolve)).toEqual([9, 8, 7, 1]);
    expect(parseColor('var(--nope)', resolve)).toBeNull();
    expect(parseColor('#fff', resolve)).toEqual([255, 255, 255, 1]); // hex never needs the DOM
    expect(seen).toEqual(['var(--brand)', 'var(--nope)']);
  });

  it('formats colours for the canvas', () => {
    expect(css([1, 2, 3, 1], 0.5)).toBe('rgba(1,2,3,0.500)');
  });
});
