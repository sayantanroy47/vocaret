/** Dictation state as reported by the native speech engine. */
export type MicState = 'idle' | 'listening' | 'speech' | 'finalizing' | 'error' | 'disabled';

/** Per-frame level snapshot from the native engine (`vocaret_level`). */
export interface MicLevel {
  /** 0..1, already dB-mapped and smoothed. */
  rms: number;
  /** 0..1, fast attack / slow release. */
  peak: number;
  /** 0..1 */
  speechProb: number;
  /** 8 values 0..1, log-spaced ~80 Hz..7.6 kHz. */
  bands: number[];
}

export const MIC_STATES: readonly MicState[] = ['idle', 'listening', 'speech', 'finalizing', 'error', 'disabled'];

/**
 * What `state` accepts: a `MicState`, or one of the engine's two closing
 * states (`finished`, `cancelled`), which the button shows as `idle`. So the
 * engine's state can be passed on as it is: `mic.state = level.state`.
 */
export type MicStateInput = MicState | 'finished' | 'cancelled';

/** The ribbon is the only family. */
export const MIC_VARIANTS = ['ribbon'] as const;
export type MicVariant = (typeof MIC_VARIANTS)[number];

export const MIC_THEMES = ['light', 'dark', 'auto'] as const;
export type MicTheme = (typeof MIC_THEMES)[number];

export const MIC_FILLS = ['gradient', 'flat'] as const;
export type MicFill = (typeof MIC_FILLS)[number];

/**
 * Where the pill opens, i.e. which side of the mic the visual is on:
 * `start` / `end` follow the writing direction, `left` / `right` do not,
 * `center` opens both ways with the mic in the middle.
 */
export const MIC_EXPANDS = ['start', 'end', 'center', 'left', 'right'] as const;
export type MicExpand = (typeof MIC_EXPANDS)[number];

export const MIC_ICON_SIDES = ['auto', 'start', 'end'] as const;
export type MicIconSide = (typeof MIC_ICON_SIDES)[number];

export const MIC_ICONS = ['mic', 'none'] as const;
export type MicIcon = (typeof MIC_ICONS)[number];

export const MIC_OPENS = ['active', 'always'] as const;
export type MicOpen = (typeof MIC_OPENS)[number];

export const MIC_VISUALS = ['strands', 'bars', 'line', 'dots', 'history', 'meter'] as const;
export type MicVisual = (typeof MIC_VISUALS)[number];

export const MIC_MOTIONS = ['auto', 'reduce', 'full'] as const;
export type MicMotion = (typeof MIC_MOTIONS)[number];

export const MIC_PRESET_NAMES = ['default', 'flat', 'mono', 'outline', 'glass', 'neon', 'compact'] as const;
export type MicPresetName = (typeof MIC_PRESET_NAMES)[number];

/** Colour options (CSS colour strings, any syntax the browser understands). Unset = theme palette. */
export type MicColourKey =
  | 'accent'
  | 'accent2'
  | 'bg'
  | 'fg'
  | 'onAccent'
  | 'error'
  | 'border'
  | 'listeningAccent'
  | 'speechAccent'
  | 'finalizingAccent';

/**
 * Every visual property of `<vocaret-mic>`. Each key is available as a JS
 * option, as an HTML attribute (kebab-case) and as a CSS custom property
 * (`--vocaret-mic-<kebab-case>`). See `OPTION_KEYS` for the authoritative table.
 */
export interface MicStyle {
  // ---- colour
  /** `gradient` (default) or `flat`: flat means no gradients on the surface, visual or spinner. */
  fill?: MicFill;
  /** Primary accent. */
  accent?: string;
  /** Secondary accent for two-colour visuals. Ignored when `fill` is flat. */
  accent2?: string;
  /** Surface colour. */
  bg?: string;
  /** Foreground: icon, idle hairline, unlit meter segments. */
  fg?: string;
  /** Icon colour on an active (accent) disc. */
  onAccent?: string;
  /** Error colour. */
  error?: string;
  /** Border colour (default: a faint tint of `fg`). */
  border?: string;
  /** Per-state accent overrides; default is `accent`. */
  listeningAccent?: string;
  speechAccent?: string;
  finalizingAccent?: string;
  /** Surface opacity 0..1. 0 gives a ghost pill (border and icon only). */
  surfaceOpacity?: number;

  // ---- surface
  /** Drop shadow strength 0 (none) .. 1. */
  shadow?: number;
  /** Glow strength 0 (none) .. 1. Gradient glow, or a solid outer ring when `fill` is flat. */
  glow?: number;
  /** Border width in px, 0 (none) .. 4. */
  borderWidth?: number;
  /** Corner radius 0 (square) .. 1 (full pill). */
  radius?: number;

  // ---- geometry
  /** Button height in px (16..256). */
  size?: number;
  /** Open width as a multiple of `size`. */
  stretch?: number;
  /** Explicit open width in px. 0 means use `stretch`. */
  openWidth?: number;
  /** Which way the pill grows from the mic: `start` (inline start), `end`, or `center` (both ways). */
  expand?: MicExpand;
  /** Side of the mic icon. `auto` puts it opposite the growth direction. */
  iconSide?: MicIconSide;
  /** `mic` or `none` (no glyph; the disc or visual still shows). */
  icon?: MicIcon;
  /** `active`: pill only while recording. `always`: stays a pill when idle. */
  open?: MicOpen;

  // ---- visual (inside the pill)
  /** Visualisation: strands | bars | line | dots | history | meter. */
  visual?: MicVisual;
  /** Bars, dots and meter segments (2..48). */
  barCount?: number;
  /** Bar, history column and dot size in px (1..16). */
  barWidth?: number;
  /** Gap between bars/columns/segments in px (0..12). */
  barGap?: number;
  /** Corner rounding of bars, columns and segments, 0 (square) .. 1 (round). */
  barRadius?: number;
  /** Line thickness in px (0.5..6). */
  lineWidth?: number;
  /** Amplitude multiplier 0..4. */
  gain?: number;
  /** Temporal and spatial smoothing 0 (raw) .. 1 (very smooth). */
  smoothing?: number;
  /** Animation speed multiplier 0.1..4. */
  speed?: number;
  /** true: symmetric around the midline. false: grow from the bottom. */
  mirror?: boolean;

  // ---- motion and theme
  /** `auto` follows prefers-reduced-motion; `reduce` or `full` forces it. */
  motion?: MicMotion;
  /** Frame-rate cap (10..120). */
  fps?: number;
  /** Palette: light | dark | auto. */
  theme?: MicTheme;
}

/** A style with every non-colour option resolved to a concrete value. */
export type ResolvedStyle = Required<Omit<MicStyle, MicColourKey>> & Pick<MicStyle, MicColourKey>;

/** The layers that feed resolution, highest precedence first. */
export interface StyleLayers {
  /** JS options object (highest). */
  js?: MicStyle;
  /** HTML attributes (`<vocaret-mic>` only). */
  attrs?: MicStyle;
  /** Preset bundle, see `MIC_PRESETS`. */
  preset?: MicPresetName;
}

/** `detail` of the `toggle` event fired by `<vocaret-mic>`. */
export interface MicToggleDetail {
  /**
   * True when the click asks to start (the state was `idle` or `error`),
   * false when it asks to stop (`listening`, `speech` or `finalizing`).
   */
  on: boolean;
  /** The state at click time. */
  state: MicState;
}

/** The `toggle` event: does not bubble; listen on the element itself. */
export type MicToggleEvent = CustomEvent<MicToggleDetail>;

/**
 * Localisable strings. Every key is optional when set through `labels`;
 * unset keys keep the English default (`MIC_DEFAULT_LABELS`).
 */
export interface MicLabels {
  /** Accessible name of the button. The `label` attribute wins over this. Default "Dictate". */
  label: string;
  /** Status text (described-by) per state. `idle` defaults to empty. */
  idle: string;
  listening: string;
  speech: string;
  finalizing: string;
  error: string;
  disabled: string;
  /** Announced (polite live region) when a take starts. Default "Listening". */
  started: string;
  /** Announced when the button returns to idle after a take or an error. Default "Stopped". */
  stopped: string;
}

export interface RendererOptions extends StyleLayers {
  /** Pause the loop while the canvas is off-screen or the tab is hidden (default true). */
  autoPause?: boolean;
  /** Ribbon: writing direction used to resolve `expand: 'start' | 'end'` (default: read from the target). */
  direction?: 'ltr' | 'rtl';
  /**
   * Called when the button's visual footprint changes (the pill), with the
   * current width in CSS px and the side it is anchored to.
   */
  onExtent?: (width: number, anchor: 'left' | 'right' | 'center') => void;
  /** Called after the style has been re-resolved (CSS, attributes, theme or scheme changed). */
  onChange?: () => void;
  /**
   * Called when the canvas is resized or re-anchored (see `box`). The backing
   * store is sized to what is drawn, so it grows when the pill opens and
   * shrinks when it has closed. Hosts that mount their own `<canvas>` re-position it here.
   */
  onLayout?: (box: CanvasBox) => void;
}

/** Where the renderer's canvas sits relative to the button's top-left corner. */
export interface CanvasBox {
  width: number;
  height: number;
  /** Offset of the canvas' top-left from the button box's top-left, CSS px. */
  left: number;
  top: number;
}
