// @vitest-environment jsdom
import { afterEach, beforeAll, describe, expect, it } from 'vitest';
import { MIC_PRESETS, RibbonRenderer, defineParlanceMic, type MicLevel, type ParlanceMicElement } from '../src';

beforeAll(() => {
  // jsdom has no canvas; the renderer already copes with a null context.
  HTMLCanvasElement.prototype.getContext = (() => null) as typeof HTMLCanvasElement.prototype.getContext;
});

const LEVEL: MicLevel = { rms: 0.4, peak: 0.6, speechProb: 0.9, bands: [0, 0.1, 0.2, 0.3, 0.4, 0.3, 0.2, 0.1] };

afterEach(() => {
  document.body.textContent = '';
});

const button = (el: Element) => el.shadowRoot!.querySelector('button')!;

describe('<parlance-mic>', () => {
  it('applies properties that were set before the element was defined', () => {
    // A framework can render the tag and assign properties before the import
    // that registers it has run: they land as plain own properties.
    const el = document.createElement('parlance-mic') as ParlanceMicElement;
    el.state = 'listening';
    el.label = 'Speak';
    el.options = { visual: 'bars', barCount: 8 };
    el.level = LEVEL;
    document.body.append(el);

    defineParlanceMic();

    expect(el.getAttribute('state')).toBe('listening');
    expect(el.state).toBe('listening');
    expect(button(el).getAttribute('aria-label')).toBe('Speak');
    expect(button(el).getAttribute('aria-pressed')).toBe('true');
    expect(el.options).toEqual({ visual: 'bars', barCount: 8 });
    expect(el.resolvedStyle.visual).toBe('bars');
    expect(el.level).toBe(LEVEL);
  });

  it('reflects state and disabled to the inner button', () => {
    defineParlanceMic();
    const el = document.createElement('parlance-mic') as ParlanceMicElement;
    document.body.append(el);
    expect(button(el).getAttribute('aria-pressed')).toBe('false');
    el.state = 'speech';
    expect(button(el).getAttribute('aria-pressed')).toBe('true');
    el.disabled = true;
    expect(button(el).disabled).toBe(true);
    let toggles = 0;
    el.addEventListener('toggle', () => toggles++);
    button(el).click();
    expect(toggles).toBe(0);
    el.disabled = false;
    button(el).click();
    expect(toggles).toBe(1);
  });

  it('survives being moved in the document', () => {
    defineParlanceMic();
    const el = document.createElement('parlance-mic') as ParlanceMicElement;
    el.setAttribute('visual', 'meter');
    document.body.append(el);
    const other = document.createElement('div');
    document.body.append(other);
    other.append(el); // disconnect + connect
    expect(el.resolvedStyle.visual).toBe('meter');
    expect(el.shadowRoot!.querySelectorAll('canvas').length).toBe(1);
  });
});

describe('RibbonRenderer', () => {
  it('restores the container position it changed', () => {
    const box = document.createElement('div');
    document.body.append(box);
    const r = new RibbonRenderer().mount(box, {});
    expect(box.style.position).toBe('relative');
    r.destroy();
    expect(box.style.position).toBe('');
    expect(box.querySelector('canvas')).toBeNull();
  });
});

describe('presets', () => {
  it('cannot be modified in place', () => {
    expect(Object.isFrozen(MIC_PRESETS)).toBe(true);
    expect(Object.isFrozen(MIC_PRESETS.glass)).toBe(true);
    expect({ ...MIC_PRESETS.glass, visual: 'bars' }.visual).toBe('bars');
  });
});
