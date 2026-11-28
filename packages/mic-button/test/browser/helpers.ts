import { cdp } from 'vitest/browser';
import { defineParlanceMic, type MicLevel, type ParlanceMicElement } from '../../src';

export const LOUD: MicLevel = { rms: 0.8, peak: 0.9, speechProb: 0.95, bands: [0.5, 0.8, 0.9, 0.8, 0.7, 0.6, 0.5, 0.4] };
export const SILENT: MicLevel = { rms: 0, peak: 0, speechProb: 0, bands: [0, 0, 0, 0, 0, 0, 0, 0] };

export const frame = () => new Promise<void>((r) => requestAnimationFrame(() => r()));
export const frames = async (n: number) => {
  for (let i = 0; i < n; i++) await frame();
};
export const wait = (ms: number) => new Promise((r) => setTimeout(r, ms));

/**
 * Waits, frame by frame, until `ok()` holds or `ms` have passed; returns
 * whether it held. For anything that eases into place: a slow machine (CI)
 * needs longer for the same animation than a fixed wait allows.
 */
export async function until(ok: () => boolean, ms = 4000): Promise<boolean> {
  const end = performance.now() + ms;
  while (performance.now() < end) {
    if (ok()) return true;
    await frame();
  }
  return ok();
}

/** A visible stage at the top-left of the test iframe (on-screen, so the loops run). */
export function stage(): HTMLDivElement {
  document.body.style.margin = '0';
  const s = document.createElement('div');
  s.style.cssText = 'position:relative;padding:60px 200px;background:#fff;color:#123';
  document.body.append(s);
  return s;
}

export function mic(attrs: Record<string, string> = {}, parent: HTMLElement = stage()): ParlanceMicElement {
  defineParlanceMic();
  const el = document.createElement('parlance-mic');
  for (const [k, v] of Object.entries(attrs)) el.setAttribute(k, v);
  parent.append(el);
  return el;
}

export const canvasOf = (el: ParlanceMicElement) => el.shadowRoot!.querySelector('canvas')!;
export const buttonOf = (el: ParlanceMicElement) => el.shadowRoot!.querySelector('button')!;

export function pixels(el: ParlanceMicElement) {
  const c = canvasOf(el);
  return { c, data: c.getContext('2d')!.getImageData(0, 0, c.width, c.height).data };
}

/** Number of painted (alpha > 8) device pixels. */
export function painted(el: ParlanceMicElement): number {
  const { data } = pixels(el);
  let n = 0;
  for (let i = 3; i < data.length; i += 4) if (data[i] > 8) n++;
  return n;
}

/** RGBA of the device pixel at CSS offset (x, y) from the host's top-left corner. */
export function pixelAt(el: ParlanceMicElement, x: number, y: number): [number, number, number, number] {
  const c = canvasOf(el);
  const hr = el.getBoundingClientRect();
  const cr = c.getBoundingClientRect();
  const k = c.width / cr.width;
  const px = Math.round((hr.left + x - cr.left) * k);
  const py = Math.round((hr.top + y - cr.top) * k);
  const d = c.getContext('2d')!.getImageData(px, py, 1, 1).data;
  return [d[0], d[1], d[2], d[3]];
}

/** Emulate media features for the page (Chrome DevTools Protocol). */
export async function emulate(features: { name: string; value: string }[]) {
  await cdp().send('Emulation.setEmulatedMedia', { features });
}

/** Computed colour of a system or CSS colour: red, green, blue (0..255) and alpha (0..1). */
export function systemColour(name: string): [number, number, number, number] {
  const p = document.createElement('span');
  p.style.cssText = `forced-color-adjust:none;background-color:${name}`;
  document.body.append(p);
  const m = /rgba?\((\d+), (\d+), (\d+)(?:, ([\d.]+))?/.exec(getComputedStyle(p).backgroundColor)!;
  p.remove();
  return [Number(m[1]), Number(m[2]), Number(m[3]), m[4] === undefined ? 1 : Number(m[4])];
}

/** `top` painted over an opaque `bottom`: what ends up on the canvas when `top` is translucent. */
export function over(top: ArrayLike<number>, bottom: ArrayLike<number>): [number, number, number] {
  const a = top[3] ?? 1;
  const mixed = (i: number) => Math.round(top[i] * a + bottom[i] * (1 - a));
  return [mixed(0), mixed(1), mixed(2)];
}

export const near = (a: ArrayLike<number>, b: ArrayLike<number>, tol = 6) =>
  Math.abs(a[0] - b[0]) <= tol && Math.abs(a[1] - b[1]) <= tol && Math.abs(a[2] - b[2]) <= tol;

/** Feed a level every frame (as a host does) until stopped. */
export function feed(el: ParlanceMicElement, level: MicLevel) {
  let on = true;
  const loop = () => {
    if (!on) return;
    el.setLevel(level);
    requestAnimationFrame(loop);
  };
  loop();
  return () => {
    on = false;
  };
}
