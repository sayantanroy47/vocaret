import type { MicPresetName, MicStyle } from './types';

/**
 * Preset bundles. Plain objects: spread them and override what you need,
 * e.g. `{ ...MIC_PRESETS.glass, visual: 'bars' }`. A preset sits below JS
 * options, attributes and CSS custom properties in the precedence order.
 */
export const MIC_PRESETS: Readonly<Record<MicPresetName, Readonly<MicStyle>>> = {
  /** Today's ribbon look. */
  default: {},
  /** Single flat colour: no shadow, no glow, no gradients. */
  flat: { fill: 'flat', shadow: 0, glow: 0 },
  /** Greyscale, thin line. Error keeps the theme's error colour so the state stays legible. */
  mono: { fill: 'flat', shadow: 0, glow: 0, accent: '#8a8f99', accent2: '#8a8f99', visual: 'line', lineWidth: 1 },
  /** Transparent surface with a 1 px border. */
  outline: { surfaceOpacity: 0, shadow: 0, glow: 0, borderWidth: 1 },
  /** Translucent surface with a soft glow. */
  glass: { surfaceOpacity: 0.55, shadow: 0.6, glow: 0.6 },
  /** Dark surface, strong glow, two-colour gradient. */
  neon: {
    bg: '#0c0e16',
    fg: '#e8ecff',
    accent: '#ff4fd8',
    accent2: '#3ff0ff',
    border: '#3ff0ff',
    glow: 1,
    shadow: 0,
    borderWidth: 1,
  },
  /** Small stretch, bars. */
  compact: { stretch: 2.1, visual: 'bars', barCount: 7, barWidth: 2.5, barGap: 2, shadow: 0.4 },
};

// Shared by every element on the page: a write to one would restyle them all.
for (const preset of Object.values(MIC_PRESETS)) Object.freeze(preset);
Object.freeze(MIC_PRESETS);

export const isPresetName = (v: unknown): v is MicPresetName =>
  typeof v === 'string' && Object.prototype.hasOwnProperty.call(MIC_PRESETS, v);
