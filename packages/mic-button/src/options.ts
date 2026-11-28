import {
  MIC_EXPANDS,
  MIC_FILLS,
  MIC_ICONS,
  MIC_ICON_SIDES,
  MIC_MOTIONS,
  MIC_OPENS,
  MIC_THEMES,
  MIC_VISUALS,
  type MicColourKey,
  type MicStyle,
  type ResolvedStyle,
} from './types';

/**
 * The single source of truth for every `<parlance-mic>` visual option.
 * The JS option name, the HTML attribute (kebab-case) and the CSS custom
 * property (`--parlance-mic-<kebab-case>`) are all derived from the key below,
 * so the three routes cannot drift apart.
 */
export type OptionKey = keyof MicStyle;
export type Primitive = string | number | boolean;
export type Group = 'Colour' | 'Surface' | 'Geometry' | 'Visual' | 'Motion';

type Spec =
  | { kind: 'number'; group: Group; min: number; max: number; def: number; int: boolean; doc: string }
  | { kind: 'enum'; group: Group; values: readonly string[]; def: string; doc: string }
  | { kind: 'bool'; group: Group; def: boolean; doc: string }
  | { kind: 'color'; group: Group; doc: string };

const num = (group: Group, min: number, max: number, def: number, doc: string, int = false): Spec => ({
  kind: 'number', group, min, max, def, int, doc,
});
const en = (group: Group, values: readonly string[], def: string, doc: string): Spec => ({ kind: 'enum', group, values, def, doc });
const bool = (group: Group, def: boolean, doc: string): Spec => ({ kind: 'bool', group, def, doc });
const colour = (group: Group, doc: string): Spec => ({ kind: 'color', group, doc });

export const SPECS: { readonly [K in OptionKey]-?: Spec } = {
  fill: en('Colour', MIC_FILLS, 'gradient', 'Gradient or flat. Flat removes every gradient (surface, visual, spinner, glow).'),
  accent: colour('Colour', 'Primary accent. Unset: theme palette.'),
  accent2: colour('Colour', 'Secondary accent for two-colour visuals (ignored when flat). Unset: theme palette.'),
  bg: colour('Colour', 'Surface colour. Unset: theme palette.'),
  fg: colour('Colour', 'Icon and idle hairline colour. Unset: theme palette.'),
  onAccent: colour('Colour', 'Icon colour on the active disc. Unset: theme palette.'),
  error: colour('Colour', 'Error colour. Unset: theme palette.'),
  border: colour('Colour', 'Border colour. Unset: faint tint of fg.'),
  listeningAccent: colour('Colour', 'Accent while listening. Unset: accent.'),
  speechAccent: colour('Colour', 'Accent while speech is detected. Unset: accent.'),
  finalizingAccent: colour('Colour', 'Accent while finalizing. Unset: accent.'),
  surfaceOpacity: num('Colour', 0, 1, 1, 'Surface opacity. 0 is a ghost pill (border and icon only).'),

  shadow: num('Surface', 0, 1, 1, 'Drop shadow strength. 0 is none.'),
  glow: num('Surface', 0, 1, 0.5, 'Glow strength. 0 is none. Radial glow, or an outer ring when flat.'),
  borderWidth: num('Surface', 0, 4, 1, 'Border width in px. 0 is none.'),
  radius: num('Surface', 0, 1, 1, 'Corner radius. 0 is square, 1 is a full pill.'),

  size: num('Geometry', 16, 256, 40, 'Button height in px.', true),
  stretch: num('Geometry', 1, 6, 3.1, 'Open width as a multiple of size.'),
  openWidth: num('Geometry', 0, 1024, 0, 'Explicit open width in px. 0 uses stretch.', true),
  expand: en('Geometry', MIC_EXPANDS, 'start', 'Which side of the mic the pill opens on: start or end (follow the writing direction), left or right (do not), or center (both sides, mic in the middle).'),
  iconSide: en('Geometry', MIC_ICON_SIDES, 'auto', 'Side of the mic icon. auto puts it opposite the growth direction.'),
  icon: en('Geometry', MIC_ICONS, 'mic', 'Mic glyph, or none.'),
  open: en('Geometry', MIC_OPENS, 'active', 'active: pill only while recording. always: stays a pill when idle.'),

  visual: en('Visual', MIC_VISUALS, 'strands', 'Visualisation inside the pill.'),
  barCount: num('Visual', 2, 48, 12, 'Bars, dots or meter segments.', true),
  barWidth: num('Visual', 1, 16, 3, 'Bar, column or dot size in px.'),
  barGap: num('Visual', 0, 12, 2, 'Gap between bars, columns or segments in px.'),
  barRadius: num('Visual', 0, 1, 1, 'Rounding of bars, columns and segments.'),
  lineWidth: num('Visual', 0.5, 6, 1.5, 'Line thickness in px (line visual).'),
  gain: num('Visual', 0, 4, 1, 'Amplitude multiplier.'),
  smoothing: num('Visual', 0, 1, 0.5, 'Smoothing: temporal for bars and meter, plus curve smoothing for line.'),
  speed: num('Visual', 0.1, 4, 1, 'Animation speed multiplier.'),
  mirror: bool('Visual', true, 'true: symmetric around the midline. false: grow from the bottom.'),

  motion: en('Motion', MIC_MOTIONS, 'auto', 'auto follows prefers-reduced-motion. reduce or full forces it.'),
  fps: num('Motion', 10, 120, 60, 'Frame-rate cap.', true),
  theme: en('Motion', MIC_THEMES, 'auto', 'Palette: light, dark, or auto (follows the system scheme).'),
};

export const OPTION_KEYS = Object.keys(SPECS) as OptionKey[];

export const COLOUR_KEYS: readonly MicColourKey[] = OPTION_KEYS.filter(
  (k): k is MicColourKey => SPECS[k].kind === 'color',
);

/** `listeningAccent` -> `listening-accent`, `accent2` -> `accent-2`. */
export const kebab = (key: string): string => key.replace(/([a-z])([A-Z0-9])/g, '$1-$2').toLowerCase();

/** HTML attribute name for an option, e.g. `bar-count`. */
export const attributeName = (key: OptionKey): string => kebab(key);

/** CSS custom property for an option, e.g. `--parlance-mic-bar-count`. */
export const cssPropertyName = (key: OptionKey): string => `--parlance-mic-${kebab(key)}`;

/** Default value of an option (colours default to undefined: the theme palette). */
export function defaultOf(key: OptionKey): Primitive | undefined {
  const s = SPECS[key];
  return s.kind === 'color' ? undefined : s.def;
}

// ---------------------------------------------------------------- validation

const warned = new Set<string>();

/** One console.warn per distinct message, for the life of the page. */
export function warnOnce(id: string, message: string): void {
  if (warned.has(id)) return;
  warned.add(id);
  if (typeof console !== 'undefined') console.warn(`[parlance-mic] ${message}`);
}

/**
 * Parse one raw value (from an attribute, a CSS custom property or a JS
 * option) into a valid value for `key`. Numbers are clamped, unknown enum
 * values and malformed numbers are ignored with a single warning.
 * Returns undefined when the value should be ignored.
 */
export function parseOption(key: OptionKey, input: unknown, source = 'option'): Primitive | undefined {
  if (input === undefined || input === null) return undefined;
  const s = String(input).trim();
  const spec = SPECS[key];
  const bad = (why: string): undefined => {
    warnOnce(`${source}:${key}:${s}`, `${source} ${key}="${s}" ignored: ${why}.`);
    return undefined;
  };
  switch (spec.kind) {
    case 'number': {
      if (s === '') return bad('empty number');
      const n = Number(s.replace(/px$/i, ''));
      if (!Number.isFinite(n)) return bad('not a number');
      const c = Math.min(spec.max, Math.max(spec.min, n));
      if (c !== n) warnOnce(`clamp:${key}`, `${key} ${s} clamped to ${c} (range ${spec.min}..${spec.max}).`);
      return spec.int ? Math.round(c) : c;
    }
    case 'bool': {
      const v = s.toLowerCase();
      if (v === '' || v === 'true' || v === '1') return true;
      if (v === 'false' || v === '0') return false;
      return bad('expected true or false');
    }
    case 'enum': {
      const v = s.toLowerCase();
      return (spec.values as readonly string[]).includes(v) ? v : bad(`expected ${spec.values.join(' | ')}`);
    }
    case 'color':
      return s === '' ? undefined : s;
  }
}

/** Build a layer from a reader that returns raw strings (or undefined). Unknown or invalid entries are dropped. */
export function readLayer(read: (key: OptionKey) => unknown, source: string): MicStyle {
  const out: Record<string, Primitive> = {};
  for (const key of OPTION_KEYS) {
    const v = parseOption(key, read(key), source);
    if (v !== undefined) out[key] = v;
  }
  return out as MicStyle;
}

/** Layer from HTML attributes on an element. */
export function readAttributes(el: Element): MicStyle {
  return readLayer((k) => el.getAttribute(attributeName(k)) ?? undefined, 'attribute');
}

/** Layer from `--parlance-mic-*` custom properties inherited by an element (missing or empty = not set). */
export function readCustomProperties(el: Element): MicStyle {
  const cs = getComputedStyle(el);
  return readLayer((k) => cs.getPropertyValue(cssPropertyName(k)).trim() || undefined, 'custom property');
}

/** Layer from a JS options object (values may be numbers, booleans or strings). */
export function readOptions(o: MicStyle | null | undefined): MicStyle {
  if (!o) return {};
  const src = o as Record<string, unknown>;
  return readLayer((k) => src[k], 'option');
}

/**
 * Resolve the effective style. Precedence, highest first:
 * JS options > HTML attributes > CSS custom properties > preset > defaults.
 */
export function resolveStyle(layers: { js?: MicStyle; attrs?: MicStyle; css?: MicStyle; preset?: MicStyle }): ResolvedStyle {
  const chain = [layers.js, layers.attrs, layers.css, layers.preset];
  const out: Record<string, unknown> = {};
  for (const key of OPTION_KEYS) {
    let v: unknown;
    for (const layer of chain) {
      const got = layer?.[key];
      if (got !== undefined) {
        v = got;
        break;
      }
    }
    if (v === undefined) v = defaultOf(key);
    if (v !== undefined) out[key] = v;
  }
  return out as ResolvedStyle;
}

/** The fully-defaulted style (no preset, no overrides). */
export const MIC_DEFAULTS: Readonly<ResolvedStyle> = resolveStyle({});

/** Entries of a style object that are set (`!== undefined`). */
export function definedOptions(style: MicStyle): [string, Primitive][] {
  return Object.entries(style).filter(([, v]) => v !== undefined) as [string, Primitive][];
}

/** Layers for a style object: only the keys that differ from the defaults. */
export function changedOptions(style: MicStyle): MicStyle {
  const out: Record<string, Primitive> = {};
  for (const key of OPTION_KEYS) {
    const v = style[key];
    if (v === undefined) continue;
    if (v === defaultOf(key)) continue;
    out[key] = v as Primitive;
  }
  return out as MicStyle;
}

// ---------------------------------------------------------------- snippets

const fmt = (v: unknown): string => (typeof v === 'string' ? v : String(v));

/** Every key set on `style`, as the explicit options it is (defaults are not dropped: a preset may sit underneath). */
export function toAttributes(style: MicStyle): string {
  return definedOptions(style)
    .map(([k, v]) => `${attributeName(k as OptionKey)}="${fmt(v)}"`)
    .join(' ');
}

/** `--parlance-mic-visual: bars;` declarations. */
export function toCssProperties(style: MicStyle): string {
  return definedOptions(style)
    .map(([k, v]) => `${cssPropertyName(k as OptionKey)}: ${fmt(v)};`)
    .join('\n');
}

/** A JS options object literal. */
export function toJsOptions(style: MicStyle): string {
  const entries = definedOptions(style);
  if (entries.length === 0) return '{}';
  const lines = entries.map(([k, v]) => `  ${k}: ${typeof v === 'string' ? `'${v}'` : String(v)},`);
  return `{\n${lines.join('\n')}\n}`;
}
