import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import {
  OPTION_KEYS,
  attributeName,
  changedOptions,
  definedOptions,
  cssPropertyName,
  kebab,
  parseOption,
  resolveStyle,
  toAttributes,
  toCssProperties,
  toJsOptions,
  type OptionKey,
} from '../src/options';
import { MIC_PRESETS } from '../src/presets';
import { MIC_PRESET_NAMES } from '../src/types';

describe('option names', () => {
  it('derives kebab-case attribute and CSS names from the key', () => {
    expect(kebab('accent2')).toBe('accent-2');
    expect(kebab('onAccent')).toBe('on-accent');
    expect(attributeName('barCount')).toBe('bar-count');
    expect(cssPropertyName('accent2')).toBe('--parlance-mic-accent-2');
    expect(cssPropertyName('onAccent')).toBe('--parlance-mic-on-accent');
    expect(cssPropertyName('size')).toBe('--parlance-mic-size');
  });

  it('gives every option a unique attribute and a unique custom property', () => {
    const attrs = OPTION_KEYS.map(attributeName);
    const props = OPTION_KEYS.map(cssPropertyName);
    expect(new Set(attrs).size).toBe(attrs.length);
    expect(new Set(props).size).toBe(props.length);
  });
});

describe('parseOption', () => {
  let warn: ReturnType<typeof vi.spyOn>;
  beforeEach(() => {
    warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
  });
  afterEach(() => warn.mockRestore());

  it('clamps numbers to their range and rounds integers', () => {
    expect(parseOption('barCount', '99')).toBe(48);
    expect(parseOption('size', '12')).toBe(16);
    expect(parseOption('barCount', '7.6')).toBe(8);
    expect(parseOption('stretch', '2.5')).toBe(2.5);
  });

  it('accepts a px suffix on numbers (CSS custom properties)', () => {
    expect(parseOption('size', '48px')).toBe(48);
  });

  it('ignores malformed numbers', () => {
    expect(parseOption('size', 'abc')).toBeUndefined();
    expect(parseOption('size', '')).toBeUndefined();
    expect(parseOption('size', undefined)).toBeUndefined();
  });

  it('normalises enum case and rejects unknown values with one warning', () => {
    expect(parseOption('visual', 'BARS')).toBe('bars');
    expect(parseOption('visual', 'aura')).toBeUndefined();
    expect(parseOption('visual', 'aura')).toBeUndefined();
    expect(warn).toHaveBeenCalledTimes(1);
  });

  it('parses booleans from attribute, CSS and JS spellings', () => {
    expect(parseOption('mirror', '')).toBe(true);
    expect(parseOption('mirror', 'true')).toBe(true);
    expect(parseOption('mirror', false)).toBe(false);
    expect(parseOption('mirror', '0')).toBe(false);
    expect(parseOption('mirror', 'maybe')).toBeUndefined();
  });

  it('keeps colour strings as written and drops empty ones', () => {
    expect(parseOption('accent', ' #ff0000 ')).toBe('#ff0000');
    expect(parseOption('accent', '  ')).toBeUndefined();
  });
});

describe('resolveStyle precedence', () => {
  it('uses defaults when nothing is set', () => {
    const s = resolveStyle({});
    expect(s.visual).toBe('strands');
    expect(s.glow).toBe(0.5);
    expect(s.accent).toBeUndefined();
  });

  it('orders JS > attributes > CSS custom properties > preset > defaults', () => {
    const s = resolveStyle({
      js: { visual: 'bars' },
      attrs: { visual: 'line', barCount: 5 },
      css: { visual: 'dots', barCount: 9, accent: '#f00' },
      preset: MIC_PRESETS.compact,
    });
    expect(s.visual).toBe('bars'); // JS wins
    expect(s.barCount).toBe(5); // attribute beats CSS
    expect(s.accent).toBe('#f00'); // CSS beats defaults
    expect(s.stretch).toBe(2.1); // preset beats defaults
    expect(s.shadow).toBe(0.4); // preset
    expect(s.barGap).toBe(2); // defaults, not in the preset
  });

  it('lets CSS and attributes override a preset', () => {
    const s = resolveStyle({ css: { fill: 'gradient' }, preset: MIC_PRESETS.flat });
    expect(s.fill).toBe('gradient');
    expect(s.shadow).toBe(0);
  });

  it('applies the preset when no higher layer sets the key', () => {
    expect(resolveStyle({ preset: MIC_PRESETS.neon }).glow).toBe(1);
    expect(resolveStyle({}).glow).toBe(0.5);
  });
});

describe('presets and snippets', () => {
  it('every preset value is valid for its option', () => {
    for (const name of MIC_PRESET_NAMES) {
      const preset = MIC_PRESETS[name];
      for (const [k, v] of Object.entries(preset)) {
        expect(parseOption(k as OptionKey, v), `${name}.${k}`).toEqual(v);
      }
    }
  });

  it('changedOptions omits values equal to the defaults', () => {
    expect(changedOptions({ visual: 'strands', glow: 0.5, accent: '#abc' })).toEqual({ accent: '#abc' });
  });

  it('attribute snippet round-trips to the same options', () => {
    const style = { ...MIC_PRESETS.compact, mirror: false, expand: 'center' as const };
    const byAttr = new Map(OPTION_KEYS.map((k) => [attributeName(k), k]));
    const parsed: Record<string, unknown> = {};
    for (const m of toAttributes(style).matchAll(/([a-z0-9-]+)="([^"]*)"/g)) {
      const key = byAttr.get(m[1]);
      expect(key, `attribute ${m[1]}`).toBeDefined();
      parsed[key!] = parseOption(key!, m[2]);
    }
    expect(parsed).toEqual(Object.fromEntries(definedOptions(style)));
  });

  it('CSS snippet declares the --parlance-mic-* names', () => {
    const css = toCssProperties({ barCount: 8, accent2: '#0af' });
    expect(css).toContain('--parlance-mic-bar-count: 8;');
    expect(css).toContain('--parlance-mic-accent-2: #0af;');
  });

  it('JS snippet is an object literal of the changed options', () => {
    expect(toJsOptions({ visual: 'bars', barCount: 8 })).toBe("{\n  visual: 'bars',\n  barCount: 8,\n}");
    expect(toJsOptions({})).toBe('{}');
  });
});
