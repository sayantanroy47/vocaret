// Visual review captures (not part of `test:browser`). Run with
//   npx vitest run --config vitest.capture.config.ts
// and MIC_CAPTURE_TAG=before|after (default "after"). PNGs land in
// <repo>/artifacts/ui-review/mic-button/ (git-ignored).
import { afterAll, beforeAll, describe, it } from 'vitest';
import { cdp, page } from 'vitest/browser';
import { MIC_PRESET_NAMES, MIC_STATES, MIC_VISUALS, defineParlanceMic, type MicLevel, type ParlanceMicElement } from '../../src';

const TAG = (import.meta.env.VITE_MIC_CAPTURE_TAG as string | undefined) ?? 'after';
const OUT = '../../../../artifacts/ui-review/mic-button';

const LEVEL: MicLevel = { rms: 0.55, peak: 0.75, speechProb: 0.95, bands: [0.35, 0.6, 0.8, 0.7, 0.5, 0.45, 0.3, 0.2] };
const wait = (ms: number) => new Promise((r) => setTimeout(r, ms));

let feeder = 0;
const mics: ParlanceMicElement[] = [];

beforeAll(() => {
  defineParlanceMic();
  document.body.style.margin = '0';
  document.body.style.font = '12px system-ui, sans-serif';
  const loop = () => {
    for (const m of mics) m.setLevel(LEVEL);
    feeder = requestAnimationFrame(loop);
  };
  feeder = requestAnimationFrame(loop);
});
afterAll(() => cancelAnimationFrame(feeder));

function grid(dark: boolean, rows: { label: string; attrs: Record<string, string> }[], cols: string[], dir: 'ltr' | 'rtl' = 'ltr') {
  const g = document.createElement('div');
  g.dir = dir;
  g.style.cssText = `display:grid;grid-template-columns:90px repeat(${cols.length}, 170px);gap:14px 8px;padding:18px;align-items:center;justify-items:center;width:max-content;background:${dark ? '#15171c' : '#ffffff'};color:${dark ? '#c9ccd4' : '#3a3f4b'}`;
  g.append(document.createElement('span'));
  for (const c of cols) {
    const h = document.createElement('b');
    h.textContent = c;
    g.append(h);
  }
  for (const r of rows) {
    const h = document.createElement('b');
    h.textContent = r.label;
    g.append(h);
    for (const c of cols) {
      const cell = document.createElement('div');
      cell.style.cssText = 'width:170px;height:64px;display:flex;align-items:center;justify-content:center';
      const m = document.createElement('parlance-mic') as ParlanceMicElement;
      for (const [k, v] of Object.entries(r.attrs)) m.setAttribute(k, v);
      m.setAttribute('theme', dark ? 'dark' : 'light');
      m.setAttribute('expand', 'center');
      if ((MIC_STATES as readonly string[]).includes(c)) m.setAttribute('state', c);
      else m.setAttribute('state', 'listening');
      mics.push(m);
      cell.append(m);
      g.append(cell);
    }
  }
  document.body.append(g);
  return g;
}

async function shot(el: HTMLElement, name: string) {
  await wait(900);
  await page.elementLocator(el).screenshot({ path: `${OUT}/${TAG}-${name}.png` });
  el.remove();
  mics.length = 0;
}

describe('capture', () => {
  const dpr = Math.round(devicePixelRatio);
  {
    for (const dark of [false, true]) {
      it(`visual x state, ${dark ? 'dark' : 'light'}`, async () => {
        const rows = MIC_VISUALS.map((v) => ({ label: v, attrs: { visual: v } }));
        const g = grid(dark, rows, [...MIC_STATES]);
        await shot(g, `matrix-${dark ? 'dark' : 'light'}-${dpr}x`);
      });
    }
  }
  it('presets x state, light and dark', async () => {
    if (dpr !== 2) return;
    for (const dark of [false, true]) {
      const rows = MIC_PRESET_NAMES.map((p) => ({ label: p, attrs: { preset: p } }));
      const g = grid(dark, rows, [...MIC_STATES]);
      await shot(g, `presets-${dark ? 'dark' : 'light'}-2x`);
    }
  });
  it('expand start/end, LTR and RTL', async () => {
    if (dpr !== 2) return;
    for (const dir of ['ltr', 'rtl'] as const) {
      const rows = (['start', 'end'] as const).map((e) => ({ label: `expand ${e}`, attrs: { visual: 'bars', size: '40' } as Record<string, string>, e }));
      const g = grid(false, rows, ['idle', 'listening', 'speech', 'finalizing'], dir);
      // grid() forces expand=center; override per row.
      const ms = [...g.querySelectorAll('parlance-mic')];
      ms.forEach((m, i) => m.setAttribute('expand', i < 4 ? 'start' : 'end'));
      await shot(g, `direction-${dir}-2x`);
    }
  });
  it('sizes 24..96, open', async () => {
    if (dpr !== 2) return;
    const g = document.createElement('div');
    g.style.cssText = 'display:flex;gap:28px;padding:24px;align-items:center;background:#fff;width:max-content';
    for (const size of [24, 32, 40, 56, 72]) {
      for (const state of ['idle', 'speech']) {
        const m = document.createElement('parlance-mic') as ParlanceMicElement;
        m.setAttribute('size', String(size));
        m.setAttribute('theme', 'light');
        m.setAttribute('expand', 'end');
        m.setAttribute('state', state);
        const box = document.createElement('div');
        box.style.cssText = `width:${size * 3.4}px;display:flex`;
        box.append(m);
        mics.push(m);
        g.append(box);
      }
    }
    document.body.append(g);
    await shot(g, 'sizes-light-2x');
  });
  it('reduced motion and forced colours', async () => {
    if (dpr !== 2) return;
    const rows = (['strands', 'bars'] as const).map((v) => ({ label: `${v} reduce`, attrs: { visual: v, motion: 'reduce' } }));
    let g = grid(false, rows, [...MIC_STATES]);
    await shot(g, 'reduced-motion-light-2x');
    await cdp().send('Emulation.setEmulatedMedia', { features: [{ name: 'forced-colors', value: 'active' }] });
    g = grid(false, [{ label: 'bars', attrs: { visual: 'bars' } }], [...MIC_STATES]);
    await shot(g, 'forced-colors-2x');
    await cdp().send('Emulation.setEmulatedMedia', { features: [] });
  });
  it('hover and press, light and dark', async () => {
    if (dpr !== 2) return;
    for (const dark of [false, true]) {
      const rows: { label: string; attrs: Record<string, string> }[] = [{ label: 'default', attrs: {} }, { label: 'outline', attrs: { preset: 'outline' } }];
      const g = grid(dark, rows, ['idle', 'hover', 'press', 'listening', 'hover rec']);
      const ms = [...g.querySelectorAll('parlance-mic')] as ParlanceMicElement[];
      ms.forEach((m, i) => {
        const col = i % 5;
        const r = (m as unknown as { renderer: { setHover(v: boolean): void; setPressed(v: boolean): void } }).renderer;
        m.setAttribute('state', col >= 3 ? 'listening' : 'idle');
        if (col === 1 || col === 2 || col === 4) r.setHover(true);
        if (col === 2) r.setPressed(true);
      });
      await shot(g, `interaction-${dark ? 'dark' : 'light'}-2x`);
    }
  });
});
