import { afterEach, describe, expect, it, vi } from 'vitest';
import { userEvent } from 'vitest/browser';
import { MIC_STATES, MIC_VISUALS, defineParlanceMic, type MicToggleEvent, type ParlanceMicElement } from '../../src';
import {
  LOUD,
  SILENT,
  buttonOf,
  canvasOf,
  emulate,
  feed,
  frames,
  mic,
  near,
  painted,
  pixelAt,
  pixels,
  stage,
  systemColour,
  until,
  wait,
} from './helpers';

afterEach(async () => {
  document.body.textContent = '';
  await emulate([]);
});

describe('keyboard and focus', () => {
  it('focuses the inner button and toggles on Enter and Space', async () => {
    const el = mic();
    const details: boolean[] = [];
    el.addEventListener('toggle', (e: MicToggleEvent) => details.push(e.detail.on));
    el.focus();
    expect(document.activeElement).toBe(el);
    expect(el.shadowRoot!.activeElement).toBe(buttonOf(el));
    await userEvent.keyboard('{Enter}');
    el.state = 'listening';
    await userEvent.keyboard(' ');
    expect(details).toEqual([true, false]);
  });

  it('a pointer click fires one non-bubbling toggle on the element only', async () => {
    const s = stage();
    const el = mic({}, s);
    const onAncestor = vi.fn();
    s.addEventListener('toggle', onAncestor);
    document.addEventListener('toggle', onAncestor);
    const onEl = vi.fn();
    el.addEventListener('toggle', onEl);
    await userEvent.click(el);
    expect(onEl).toHaveBeenCalledTimes(1);
    expect((onEl.mock.calls[0][0] as MicToggleEvent).detail).toEqual({ on: true, state: 'idle' });
    expect(onAncestor).not.toHaveBeenCalled();
    document.removeEventListener('toggle', onAncestor);
  });
});

describe('live region', () => {
  it('announces coarse transitions and stays silent on listening <-> speech', async () => {
    const el = mic();
    const live = el.shadowRoot!.querySelector('[aria-live="polite"]')!;
    const changes: string[] = [];
    const mo = new MutationObserver(() => changes.push(live.textContent ?? ''));
    mo.observe(live, { childList: true, characterData: true, subtree: true });
    el.state = 'listening';
    await frames(1);
    for (let i = 0; i < 6; i++) {
      el.state = i % 2 ? 'listening' : 'speech';
      await frames(1);
    }
    el.state = 'finalizing';
    await frames(1);
    el.state = 'idle';
    await frames(1);
    mo.disconnect();
    expect(changes).toEqual(['Listening', 'Transcribing', 'Stopped']);
  });
});

describe('forced colours', () => {
  it('draws with system colours and keeps the canvas visible', async () => {
    await emulate([{ name: 'forced-colors', value: 'active' }]);
    expect(matchMedia('(forced-colors: active)').matches).toBe(true);
    const face = systemColour('ButtonFace');
    const hi = systemColour('Highlight');
    const el = mic({ size: '40' });
    await frames(3);
    // Idle: the surface near the bottom edge is ButtonFace.
    expect(near(pixelAt(el, 20, 34), face, 10), `surface ${pixelAt(el, 20, 34)} vs ${face}`).toBe(true);
    el.state = 'listening';
    // Recording: the disc below the glyph is Highlight, once the state has eased in.
    await until(() => near(pixelAt(el, 20, 32), hi, 10));
    // What the platform does with the same colour in the places the renderer uses it.
    const probeIn = (parent: Node) => {
      const p = document.createElement('span');
      p.style.cssText = 'display:none;forced-color-adjust:none';
      p.style.backgroundColor = 'Highlight';
      parent.appendChild(p);
      const out = getComputedStyle(p).backgroundColor;
      p.remove();
      return out;
    };
    const scratch = (style: string) => {
      const c = document.createElement('canvas');
      c.width = c.height = 4;
      const x = c.getContext('2d')!;
      x.fillStyle = style;
      x.fillRect(0, 0, 4, 4);
      return `${x.fillStyle}=>${Array.from(x.getImageData(1, 1, 1, 1).data)}`;
    };
    const seen =
      `disc ${pixelAt(el, 20, 32)} vs Highlight ${hi}; samples (9,20) ${pixelAt(el, 9, 20)} (31,20) ${pixelAt(el, 31, 20)} ` +
      `(20,7) ${pixelAt(el, 20, 7)} (20,36) ${pixelAt(el, 20, 36)}; ButtonFace ${face} ButtonText ${systemColour('ButtonText')} ` +
      `HighlightText ${systemColour('HighlightText')}; probe in canvas ${probeIn(canvasOf(el))}, in host ${probeIn(el)}, ` +
      `in body ${probeIn(document.body)}; scratch ${scratch('rgb(5, 0, 73)')} | ${scratch('Highlight')}; ` +
      `reduced-motion ${matchMedia('(prefers-reduced-motion: reduce)').matches} dark ${matchMedia('(prefers-color-scheme: dark)').matches} ` +
      `dpr ${devicePixelRatio} canvas ${canvasOf(el).width}x${canvasOf(el).height}`;
    expect(near(pixelAt(el, 20, 32), hi, 10), seen).toBe(true);
    // The hit-area button never paints over the canvas.
    expect(getComputedStyle(buttonOf(el)).backgroundColor).toBe('rgba(0, 0, 0, 0)');
  });

  it('switches when the media feature changes on a mounted element', async () => {
    const el = mic({ size: '40', state: 'listening', preset: 'flat' });
    // Settled in the ordinary palette first (two equal samples a few frames apart).
    let last = pixelAt(el, 20, 32);
    await until(() => {
      const now = pixelAt(el, 20, 32);
      const same = now[3] > 250 && near(now, last, 1);
      last = now;
      return same;
    });
    await frames(4);
    const before = pixelAt(el, 20, 32);
    await emulate([{ name: 'forced-colors', value: 'active' }]);
    const hi = () => systemColour('Highlight');
    await until(() => near(pixelAt(el, 20, 32), hi(), 10));
    expect(near(pixelAt(el, 20, 32), hi(), 10), `disc ${pixelAt(el, 20, 32)} vs ${hi()}`).toBe(true);
    expect(near(before, hi(), 10), `before ${before} vs ${hi()}`).toBe(false);
  });
});

describe('reduced motion', () => {
  for (const how of ['media', 'attribute'] as const) {
    it(`opens the pill without animation while recording (${how})`, async () => {
      if (how === 'media') await emulate([{ name: 'prefers-reduced-motion', value: 'reduce' }]);
      const el = mic(how === 'attribute' ? { motion: 'reduce' } : {});
      await frames(2);
      expect(buttonOf(el).getBoundingClientRect().width).toBeCloseTo(40, 0);
      el.state = 'listening';
      await frames(2);
      // Fully open on the first frames: no spring.
      expect(buttonOf(el).getBoundingClientRect().width).toBeCloseTo(124, 0);
      el.state = 'finalizing';
      await frames(2);
      expect(buttonOf(el).getBoundingClientRect().width).toBeCloseTo(40, 0);
    });
  }

  it('stops repainting once the picture is static', async () => {
    await emulate([{ name: 'prefers-reduced-motion', value: 'reduce' }]);
    const el = mic();
    const ctx = canvasOf(el).getContext('2d')!;
    let draws = 0;
    const clear = ctx.clearRect.bind(ctx);
    ctx.clearRect = (...a: Parameters<typeof ctx.clearRect>) => {
      draws++;
      clear(...a);
    };
    el.state = 'listening';
    const stop = feed(el, LOUD); // the same level every frame
    await wait(700);
    draws = 0;
    await wait(400);
    expect(draws, 'listening with a constant level').toBeLessThanOrEqual(2);
    stop();
    el.state = 'finalizing';
    // The level releases over ~2 s (peak hold); after that nothing changes.
    await wait(2500);
    draws = 0;
    await wait(400);
    expect(draws, 'finalizing').toBeLessThanOrEqual(2);
  });
});

describe('canvas pixels', () => {
  it('paints more while the pill is open and nothing outside the pill', async () => {
    const el = mic({ preset: 'flat', visual: 'bars' });
    await frames(3);
    const idle = painted(el);
    el.state = 'listening';
    const stop = feed(el, LOUD);
    await wait(700);
    stop();
    const open = painted(el);
    expect(open).toBeGreaterThan(idle * 2);
    // Flat preset: no shadow, no glow. Every painted pixel lies inside the pill (the hit area).
    const { c, data } = pixels(el);
    const cr = c.getBoundingClientRect();
    const br = buttonOf(el).getBoundingClientRect();
    const k = c.width / cr.width;
    let outside = 0;
    for (let y = 0; y < c.height; y++) {
      for (let x = 0; x < c.width; x++) {
        if (data[(y * c.width + x) * 4 + 3] === 0) continue;
        const px = cr.left + (x + 0.5) / k;
        const py = cr.top + (y + 0.5) / k;
        if (px < br.left - 1 || px > br.right + 1 || py < br.top - 1 || py > br.bottom + 1) outside++;
      }
    }
    expect(outside).toBe(0);
  });

  it('starts a new take with clean visual buffers', async () => {
    const el = mic({ preset: 'flat', visual: 'history', expand: 'end' });
    el.state = 'listening';
    let stop = feed(el, LOUD);
    await wait(900);
    stop();
    el.state = 'idle';
    await wait(900);
    el.setLevel(SILENT);
    el.state = 'listening';
    stop = feed(el, SILENT);
    await wait(450);
    stop();
    // Columns are accent blue (b >> r); the surface is near-neutral. Look above and
    // below the midline, between the disc and the far end of the pill.
    const { c, data } = pixels(el);
    const cr = c.getBoundingClientRect();
    const br = buttonOf(el).getBoundingClientRect();
    const k = c.width / cr.width;
    const cy = (br.top + br.bottom) / 2;
    let stale = 0;
    for (let y = 0; y < c.height; y++) {
      const py = cr.top + (y + 0.5) / k;
      if (Math.abs(py - cy) < 5 || Math.abs(py - cy) > 14) continue;
      for (let x = 0; x < c.width; x++) {
        const px = cr.left + (x + 0.5) / k;
        if (px < br.left + 44 || px > br.right - 18) continue;
        const i = (y * c.width + x) * 4;
        if (data[i + 3] > 0 && data[i + 2] - data[i] > 60) stale++;
      }
    }
    expect(stale).toBe(0);
  });

  it('renders every visual in every state without errors', async () => {
    const errors: unknown[] = [];
    const onError = (e: ErrorEvent) => errors.push(e.error);
    window.addEventListener('error', onError);
    const s = stage();
    s.style.display = 'grid';
    s.style.gridTemplateColumns = 'repeat(6, 140px)';
    s.style.padding = '10px 60px';
    const all: ParlanceMicElement[] = [];
    for (const visual of MIC_VISUALS) for (const state of MIC_STATES) all.push(mic({ visual, state, expand: 'end' }, s));
    const stops = all.map((m) => feed(m, LOUD));
    await wait(400);
    stops.forEach((f) => f());
    window.removeEventListener('error', onError);
    expect(errors).toEqual([]);
    for (const m of all) expect(painted(m), `${m.getAttribute('visual')} ${m.state}`).toBeGreaterThan(200);
  });
});

describe('backing store', () => {
  it('is sized to the disc while closed and grows when the pill opens', async () => {
    const el = mic({ size: '40' });
    await frames(2);
    const c = canvasOf(el);
    const dpr = devicePixelRatio;
    expect(c.width).toBe(Math.round(78 * dpr)); // 40 + 2 * 19 padding
    el.state = 'listening';
    expect(c.width).toBe(Math.round(162 * dpr)); // 40 * 3.1 + 2 * 19, before the first frame
    el.state = 'idle';
    await wait(900);
    expect(c.width).toBe(Math.round(78 * dpr));
  });

  it('is capped for very large buttons at high DPR', async () => {
    const real = Object.getOwnPropertyDescriptor(window, 'devicePixelRatio');
    Object.defineProperty(window, 'devicePixelRatio', { value: 3, configurable: true });
    try {
      const el = mic({ size: '256', stretch: '6', open: 'always' });
      await frames(2);
      const c = canvasOf(el);
      expect(c.width * c.height).toBeLessThanOrEqual(4 * 1024 * 1024);
      expect(parseFloat(c.style.width)).toBeGreaterThan(1536); // still the full pill in CSS px
    } finally {
      if (real) Object.defineProperty(window, 'devicePixelRatio', real);
      else delete (window as { devicePixelRatio?: number }).devicePixelRatio;
    }
  });
});

describe('colour inputs', () => {
  it('resolves var() and currentColor through the DOM', async () => {
    const s = stage();
    s.style.setProperty('--brand', 'rgb(255, 0, 0)');
    s.style.setProperty('--brand-2', 'oklch(0.6 0.2 145)');
    s.style.color = 'rgb(0, 0, 255)';
    const byAttr = mic({ preset: 'flat', accent: 'var(--brand)', state: 'listening' }, s);
    const byCurrent = mic({ preset: 'flat', accent: 'currentColor', state: 'listening' }, s);
    const byCss = mic({ preset: 'flat', state: 'listening' }, s);
    byCss.style.setProperty('--parlance-mic-accent', 'var(--brand-2)');
    byCss.refreshTheme();
    await wait(1000);
    expect(near(pixelAt(byAttr, 20, 32), [255, 0, 0], 4), String(pixelAt(byAttr, 20, 32))).toBe(true);
    expect(near(pixelAt(byCurrent, 20, 32), [0, 0, 255], 4), String(pixelAt(byCurrent, 20, 32))).toBe(true);
    const g = pixelAt(byCss, 20, 32);
    expect(g[1]).toBeGreaterThan(g[0] + 40); // oklch green
  });

  it('falls back to the theme with one warning for a var() that resolves to nothing', async () => {
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    const el = mic({ preset: 'flat', accent: 'var(--missing)', state: 'listening', theme: 'light' });
    await wait(1000);
    expect(near(pixelAt(el, 20, 32), [0x4b, 0x55, 0xf2], 4), String(pixelAt(el, 20, 32))).toBe(true);
    expect(warn.mock.calls.filter((c) => String(c[0]).includes('var(--missing)'))).toHaveLength(1);
    warn.mockRestore();
  });
});

describe('direction', () => {
  for (const dir of ['ltr', 'rtl'] as const) {
    it(`expand="start" grows toward the inline start (${dir})`, async () => {
      const s = stage();
      s.dir = dir;
      const el = mic({ preset: 'flat', expand: 'start', state: 'listening' }, s);
      await wait(600);
      const { c, data } = pixels(el);
      const cr = c.getBoundingClientRect();
      const hr = el.getBoundingClientRect();
      const k = c.width / cr.width;
      let left = 0;
      let right = 0;
      for (let y = 0; y < c.height; y++) {
        for (let x = 0; x < c.width; x++) {
          if (data[(y * c.width + x) * 4 + 3] < 9) continue;
          const px = cr.left + (x + 0.5) / k;
          if (px < hr.left - 2) left++;
          else if (px > hr.right + 2) right++;
        }
      }
      if (dir === 'ltr') expect(left).toBeGreaterThan(1000), expect(right).toBe(0);
      else expect(right).toBeGreaterThan(1000), expect(left).toBe(0);
    });

    // Painted pixels left and right of the element's own box.
    const sides = (el: ParlanceMicElement) => {
      const { c, data } = pixels(el);
      const cr = c.getBoundingClientRect();
      const hr = el.getBoundingClientRect();
      const k = c.width / cr.width;
      let left = 0;
      let right = 0;
      for (let y = 0; y < c.height; y++) {
        for (let x = 0; x < c.width; x++) {
          if (data[(y * c.width + x) * 4 + 3] < 9) continue;
          const px = cr.left + (x + 0.5) / k;
          if (px < hr.left - 2) left++;
          else if (px > hr.right + 2) right++;
        }
      }
      return { left, right };
    };

    for (const side of ['left', 'right'] as const) {
      it(`expand="${side}" opens to the ${side} whatever the writing direction (${dir})`, async () => {
        const s = stage();
        s.dir = dir;
        // icon-side is relative to the writing direction and must not flip a physical side.
        const el = mic({ preset: 'flat', expand: side, 'icon-side': 'start', state: 'listening' }, s);
        await until(() => sides(el)[side] > 1000);
        const got = sides(el);
        expect(got[side]).toBeGreaterThan(1000);
        expect(got[side === 'left' ? 'right' : 'left']).toBe(0);
      });
    }

    it(`expand="center" opens both ways (${dir})`, async () => {
      const s = stage();
      s.dir = dir;
      const el = mic({ preset: 'flat', expand: 'center', state: 'listening' }, s);
      await until(() => sides(el).left > 500 && sides(el).right > 500);
      const got = sides(el);
      expect(got.left).toBeGreaterThan(500);
      expect(Math.abs(got.left - got.right)).toBeLessThan(got.left * 0.1); // symmetric
    });
  }
});

describe('lifecycle', () => {
  it('applies properties set before define', async () => {
    const el = document.createElement('late-mic') as ParlanceMicElement;
    el.state = 'listening';
    el.labels = { listening: 'Écoute' };
    el.options = { visual: 'meter' };
    el.level = LOUD;
    stage().append(el);
    defineParlanceMic('late-mic');
    await frames(2);
    expect(buttonOf(el).getAttribute('aria-pressed')).toBe('true');
    expect(el.shadowRoot!.getElementById('status')!.textContent).toBe('Écoute');
    expect(el.resolvedStyle.visual).toBe('meter');
    expect(canvasOf(el).width).toBeGreaterThan(100 * devicePixelRatio); // open pill
  });

  it('survives connect, disconnect and move', async () => {
    const el = mic({ state: 'listening' });
    await frames(2);
    const other = stage();
    other.append(el);
    await frames(2);
    expect(el.shadowRoot!.querySelectorAll('canvas')).toHaveLength(1);
    expect(painted(el)).toBeGreaterThan(500);
    el.remove();
    expect(el.shadowRoot!.querySelectorAll('canvas')).toHaveLength(0);
    other.append(el);
    await frames(2);
    expect(el.shadowRoot!.querySelectorAll('canvas')).toHaveLength(1);
    expect(painted(el)).toBeGreaterThan(500);
  });
});
