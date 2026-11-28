import { warnOnce } from './options';
import type { MicColourKey, ResolvedStyle } from './types';

/** [r, g, b] 0..255 and alpha 0..1. */
export type RGBA = [number, number, number, number];

export interface Palette {
  accent: RGBA;
  accent2: RGBA;
  bg: RGBA;
  fg: RGBA;
  onAccent: RGBA;
  error: RGBA;
  /** null: derived from `fg` by the renderers. */
  border: RGBA | null;
  listening: RGBA;
  speech: RGBA;
  finalizing: RGBA;
  /** True when any per-state accent differs from `accent`. */
  stateTint: boolean;
  /** True when the surface is dark; renderers pick blend modes from it. */
  dark: boolean;
}

/** Theme palettes used when a colour option is unset. */
export const LIGHT: Record<Exclude<MicColourKey, 'border' | 'listeningAccent' | 'speechAccent' | 'finalizingAccent'>, string> = {
  accent: '#4b55f2',
  accent2: '#16b4d2',
  bg: '#eef0f5',
  fg: '#353b4a',
  onAccent: '#ffffff',
  error: '#d93d42',
};

export const DARK: typeof LIGHT = {
  accent: '#6f7bff',
  accent2: '#3fd8e6',
  bg: '#2a2e38',
  fg: '#d9dce4',
  onAccent: '#ffffff',
  error: '#f0555a',
};

const hex = (s: string): RGBA | null => {
  const m = /^#([0-9a-f]{3,8})$/i.exec(s);
  if (!m) return null;
  let h = m[1];
  if (h.length === 3 || h.length === 4) h = [...h].map((c) => c + c).join('');
  if (h.length !== 6 && h.length !== 8) return null;
  const n = (i: number) => parseInt(h.slice(i, i + 2), 16);
  return [n(0), n(2), n(4), h.length === 8 ? n(6) / 255 : 1];
};

let probe: CanvasRenderingContext2D | null | undefined;

const RGB = /^rgba?\(\s*([\d.]+)[,\s]+([\d.]+)[,\s]+([\d.]+)(?:\s*[,/]\s*([\d.]+)(%?))?\s*\)$/i;

/** `rgb(1, 2, 3)` / `rgba(1, 2, 3, 0.5)` / `rgb(1 2 3 / 50%)`, as computed styles serialise them. */
const rgbFn = (s: string): RGBA | null => {
  const m = RGB.exec(s);
  if (!m) return null;
  const a = m[4] === undefined ? 1 : Number(m[4]) / (m[5] ? 100 : 1);
  return [Number(m[1]), Number(m[2]), Number(m[3]), a < 0 ? 0 : a > 1 ? 1 : a];
};

/** Parse a concrete CSS colour with a 1x1 canvas (named colours, hsl(), oklch(), ...). */
function viaCanvas(s: string): RGBA | null {
  if (probe === undefined) {
    probe = typeof document !== 'undefined' ? document.createElement('canvas').getContext('2d', { willReadFrequently: true }) : null;
    if (probe) probe.canvas.width = probe.canvas.height = 1;
  }
  if (!probe) return null;
  // An invalid assignment leaves fillStyle unchanged.
  probe.fillStyle = '#010203';
  probe.fillStyle = s;
  if (probe.fillStyle === '#010203' && s.replace(/\s/g, '') !== '#010203') return null;
  probe.clearRect(0, 0, 1, 1);
  probe.fillRect(0, 0, 1, 1);
  const d = probe.getImageData(0, 0, 1, 1).data;
  return [d[0], d[1], d[2], d[3] / 255];
}

/**
 * Resolves a CSS colour in the context of an element (so `var(--x)`,
 * `currentColor` and system colours work) to its computed string, or null
 * when it is not a valid colour there.
 */
export type ColourResolver = (value: string) => string | null;

/**
 * Parse any CSS colour. Hex is parsed directly. With a resolver, anything
 * else is resolved through the DOM first (`var()`, `currentColor`, system
 * colours); without one, through a 1x1 canvas. Null when invalid.
 */
export function parseColor(input: string, resolve?: ColourResolver): RGBA | null {
  const s = input.trim();
  if (!s) return null;
  const h = hex(s);
  if (h) return h;
  if (resolve) {
    const computed = resolve(s);
    if (computed === null) return null;
    return rgbFn(computed) ?? hex(computed) ?? viaCanvas(computed);
  }
  return rgbFn(s) ?? viaCanvas(s);
}

/**
 * A resolver that computes colours on a hidden probe inside `parent` (it
 * inherits custom properties and `color` from there). Plain invalid values
 * are rejected by the style parser; a `var()` that resolves to nothing falls
 * back to `transparent` (the initial background colour) and is rejected too.
 */
export function domColourResolver(parent: () => Element | null): ColourResolver {
  let el: HTMLElement | null = null;
  return (value) => {
    const p = parent();
    if (!p || typeof getComputedStyle === 'undefined') return null;
    el ??= document.createElement('span');
    el.style.cssText = 'display:none;forced-color-adjust:none';
    el.style.backgroundColor = value;
    if (!el.style.backgroundColor) return null;
    p.appendChild(el);
    const out = getComputedStyle(el).backgroundColor;
    el.remove();
    if (!out) return null;
    if (/var\(/i.test(value) && !/transparent/i.test(value) && /^(transparent|rgba\(0, 0, 0, 0\))$/i.test(out)) return null;
    return out;
  };
}

export const mix = (a: RGBA, b: RGBA, t: number): RGBA => {
  const u = t < 0 ? 0 : t > 1 ? 1 : t;
  return [a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u, a[2] + (b[2] - a[2]) * u, a[3] + (b[3] - a[3]) * u];
};

export const WHITE: RGBA = [255, 255, 255, 1];
export const BLACK: RGBA = [0, 0, 0, 1];

export function css(c: RGBA, alpha = 1): string {
  const a = c[3] * alpha;
  return `rgba(${c[0] | 0},${c[1] | 0},${c[2] | 0},${a <= 0 ? 0 : a >= 1 ? 1 : a.toFixed(3)})`;
}

export function luminance(c: RGBA): number {
  const f = (v: number) => {
    const x = v / 255;
    return x <= 0.04045 ? x / 12.92 : ((x + 0.055) / 1.055) ** 2.4;
  };
  return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]);
}

export function prefersDark(): boolean {
  return typeof matchMedia !== 'undefined' && matchMedia('(prefers-color-scheme: dark)').matches;
}

const parseOrFallback = (key: string, value: string | undefined, fallback: RGBA, resolve?: ColourResolver): RGBA => {
  if (value === undefined) return fallback;
  const c = parseColor(value, resolve);
  if (c) return c;
  warnOnce(`colour:${key}:${value}`, `colour ${key}="${value}" is not a valid CSS colour; using the theme colour.`);
  return fallback;
};

/**
 * Build the palette from a resolved style. Unset colours come from the theme
 * (`light`, `dark`, or `auto` which follows `prefersDark`). Never call per frame.
 */
export function buildPalette(st: ResolvedStyle, prefersDarkScheme: boolean, resolve?: ColourResolver): Palette {
  const parseBorder = (v: string): RGBA | null => {
    const c = parseColor(v, resolve);
    if (!c) warnOnce(`colour:border:${v}`, `colour border="${v}" is not a valid CSS colour; ignored.`);
    return c;
  };
  const dark = st.theme === 'dark' || (st.theme === 'auto' && prefersDarkScheme);
  const base = dark ? DARK : LIGHT;
  const fb = (k: keyof typeof LIGHT) => hex(base[k])!;
  const pick = (k: keyof typeof LIGHT) => parseOrFallback(k, st[k], fb(k), resolve);
  const accent = pick('accent');
  const bgC = pick('bg');
  const listening = parseOrFallback('listeningAccent', st.listeningAccent, accent, resolve);
  const speech = parseOrFallback('speechAccent', st.speechAccent, accent, resolve);
  const finalizing = parseOrFallback('finalizingAccent', st.finalizingAccent, accent, resolve);
  const sameAsAccent = (c: RGBA) => c[0] === accent[0] && c[1] === accent[1] && c[2] === accent[2] && c[3] === accent[3];
  return {
    accent,
    accent2: pick('accent2'),
    bg: bgC,
    fg: pick('fg'),
    onAccent: pick('onAccent'),
    error: pick('error'),
    border: st.border ? parseBorder(st.border) : null,
    listening,
    speech,
    finalizing,
    stateTint: !sameAsAccent(listening) || !sameAsAccent(speech) || !sameAsAccent(finalizing),
    dark: luminance(bgC) < 0.2,
  };
}

/**
 * Palette for `forced-colors: active` (Windows high contrast): system colours
 * only, resolved through the DOM so the canvas matches the user's scheme.
 * `disabled` draws the glyph and border in GrayText.
 */
export function forcedPalette(resolve: ColourResolver, disabled: boolean): Palette {
  const sys = (name: string, fb: RGBA): RGBA => parseColor(name, resolve) ?? fb;
  const face = sys('ButtonFace', WHITE);
  const text = sys(disabled ? 'GrayText' : 'ButtonText', BLACK);
  const hi = sys('Highlight', [0, 120, 215, 1]);
  return {
    accent: hi,
    accent2: hi,
    bg: face,
    fg: text,
    onAccent: sys('HighlightText', WHITE),
    error: hi,
    border: text,
    listening: hi,
    speech: hi,
    finalizing: hi,
    stateTint: false,
    dark: luminance(face) < 0.2,
  };
}
