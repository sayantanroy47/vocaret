// @vitest-environment jsdom
import { afterEach, beforeAll, describe, expect, it, vi } from 'vitest';
import {
  MIC_DEFAULT_LABELS,
  MIC_PRESETS,
  VocaretMicElement,
  RibbonRenderer,
  defineVocaretMic,
  type MicLevel,
  type MicState,
  type MicToggleEvent,
} from '../src';

beforeAll(() => {
  // jsdom has no canvas; the renderer already copes with a null context.
  HTMLCanvasElement.prototype.getContext = (() => null) as typeof HTMLCanvasElement.prototype.getContext;
});

const LEVEL: MicLevel = { rms: 0.4, peak: 0.6, speechProb: 0.9, bands: [0, 0.1, 0.2, 0.3, 0.4, 0.3, 0.2, 0.1] };

afterEach(() => {
  document.body.textContent = '';
});

const button = (el: Element) => el.shadowRoot!.querySelector('button')!;

describe('<vocaret-mic>', () => {
  it('applies properties that were set before the element was defined', () => {
    // A framework can render the tag and assign properties before the import
    // that registers it has run: they land as plain own properties.
    const el = document.createElement('vocaret-mic') as VocaretMicElement;
    el.state = 'listening';
    el.label = 'Speak';
    el.options = { visual: 'bars', barCount: 8 };
    el.level = LEVEL;
    document.body.append(el);

    defineVocaretMic();

    expect(el.getAttribute('state')).toBe('listening');
    expect(el.state).toBe('listening');
    expect(button(el).getAttribute('aria-label')).toBe('Speak');
    expect(button(el).getAttribute('aria-pressed')).toBe('true');
    expect(el.options).toEqual({ visual: 'bars', barCount: 8 });
    expect(el.resolvedStyle.visual).toBe('bars');
    expect(el.level).toBe(LEVEL);
  });

  it('reflects state and disabled to the inner button', () => {
    defineVocaretMic();
    const el = document.createElement('vocaret-mic') as VocaretMicElement;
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

  it('takes disabled="false" as not disabled', () => {
    // What React 18 writes for disabled={false} on a custom element.
    defineVocaretMic();
    const el = document.createElement('vocaret-mic') as VocaretMicElement;
    el.setAttribute('disabled', 'false');
    document.body.append(el);
    expect(el.disabled).toBe(false);
    expect(button(el).disabled).toBe(false);
    el.setAttribute('disabled', '');
    expect(el.disabled).toBe(true);
    expect(button(el).disabled).toBe(true);
  });

  it('clears the level when it is set to null', () => {
    defineVocaretMic();
    const el = document.createElement('vocaret-mic') as VocaretMicElement;
    document.body.append(el);
    el.level = LEVEL;
    expect(el.level).toBe(LEVEL);
    el.level = null;
    expect(el.level).toBeNull();
  });

  it('survives being moved in the document', () => {
    defineVocaretMic();
    const el = document.createElement('vocaret-mic') as VocaretMicElement;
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

const mount = (attrs: Record<string, string> = {}) => {
  defineVocaretMic();
  const el = document.createElement('vocaret-mic');
  for (const [k, v] of Object.entries(attrs)) el.setAttribute(k, v);
  document.body.append(el);
  return el;
};
const liveRegion = (el: Element) => el.shadowRoot!.querySelector('[aria-live="polite"]')!;

describe('toggle event', () => {
  it('does not bubble, and says whether the click starts or stops', () => {
    const wrapper = document.createElement('details');
    document.body.append(wrapper);
    const el = mount();
    wrapper.append(el);
    let ancestor = 0;
    wrapper.addEventListener('toggle', () => ancestor++);
    document.addEventListener('toggle', () => ancestor++);
    const seen: { on: boolean; state: MicState; bubbles: boolean }[] = [];
    el.addEventListener('toggle', (e: MicToggleEvent) => seen.push({ ...e.detail, bubbles: e.bubbles }));
    for (const s of ['idle', 'listening', 'speech', 'finalizing', 'error'] as const) {
      el.state = s;
      button(el).click();
    }
    expect(ancestor).toBe(0);
    expect(seen).toEqual([
      { on: true, state: 'idle', bubbles: false },
      { on: false, state: 'listening', bubbles: false },
      { on: false, state: 'speech', bubbles: false },
      { on: false, state: 'finalizing', bubbles: false },
      { on: true, state: 'error', bubbles: false },
    ]);
  });
});

describe('labels and announcements', () => {
  it('localises the accessible name and the status texts; the label attribute wins', () => {
    const el = mount();
    el.labels = { label: 'Diktieren', listening: 'Hört zu', speech: 'Sprache erkannt' };
    expect(button(el).getAttribute('aria-label')).toBe('Diktieren');
    el.state = 'speech';
    expect(el.shadowRoot!.getElementById('status')!.textContent).toBe('Sprache erkannt');
    el.setAttribute('label', 'Dictée');
    expect(button(el).getAttribute('aria-label')).toBe('Dictée');
    el.removeAttribute('label');
    expect(el.label).toBe('Diktieren');
    el.labels = null;
    expect(el.labels).toEqual(MIC_DEFAULT_LABELS);
    expect(button(el).getAttribute('aria-label')).toBe('Dictate');
  });

  it('announces coarse transitions only, politely', () => {
    const el = mount();
    const live = liveRegion(el);
    expect(live.getAttribute('role')).toBe('status');
    expect(live.textContent).toBe(''); // the initial state is not announced
    const said: string[] = [];
    const log = () => said.push(live.textContent ?? '');
    for (const s of ['listening', 'speech', 'listening', 'speech', 'finalizing', 'idle', 'error', 'idle', 'disabled', 'idle'] as const) {
      const before = live.textContent;
      el.state = s;
      if (live.textContent !== before) log();
    }
    expect(said).toEqual(['Listening', 'Transcribing', 'Stopped', 'Microphone error', 'Stopped']);
  });

  it('announces with the localised strings', () => {
    const el = mount();
    el.labels = { started: 'Aufnahme läuft', stopped: 'Beendet' };
    el.state = 'listening';
    expect(liveRegion(el).textContent).toBe('Aufnahme läuft');
    el.state = 'idle';
    expect(liveRegion(el).textContent).toBe('Beendet');
  });
});

describe('diagnostics', () => {
  it("takes the engine's finished and cancelled as idle, without a warning", () => {
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    defineVocaretMic();
    const el = document.createElement('vocaret-mic') as VocaretMicElement;
    document.body.append(el);
    el.state = 'speech';
    el.state = 'finished';
    expect(el.state).toBe('idle');
    expect(el.getAttribute('state')).toBe('idle');
    expect(button(el).getAttribute('aria-pressed')).toBe('false');
    el.state = 'listening';
    el.setAttribute('state', 'cancelled');
    expect(el.state).toBe('idle');
    expect(button(el).getAttribute('aria-pressed')).toBe('false');
    expect(warn).not.toHaveBeenCalled();
    warn.mockRestore();
  });

  it('warns once for an unknown preset and an unknown state', () => {
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    const el = mount({ preset: 'shiny' });
    el.setAttribute('preset', 'flat');
    el.setAttribute('preset', 'shiny');
    el.setAttribute('state', 'recording');
    el.setAttribute('state', 'idle');
    el.setAttribute('state', 'recording');
    const msgs = warn.mock.calls.map((c) => String(c[0]));
    expect(msgs.filter((m) => m.includes('preset="shiny"'))).toHaveLength(1);
    expect(msgs.filter((m) => m.includes('state="recording"'))).toHaveLength(1);
    expect(el.preset).toBe('default');
    expect(el.state).toBe('idle');
    warn.mockRestore();
  });

  it('warns when the tag is already defined by another class', () => {
    const warn = vi.spyOn(console, 'warn').mockImplementation(() => {});
    customElements.define('other-mic', class extends HTMLElement {});
    defineVocaretMic('other-mic');
    defineVocaretMic(); // same package: silent
    defineVocaretMic('own-mic');
    defineVocaretMic('own-mic');
    expect(warn).toHaveBeenCalledTimes(1);
    expect(String(warn.mock.calls[0][0])).toContain('<other-mic> is already defined by another class');
    expect(customElements.get('own-mic')!.prototype).toBeInstanceOf(VocaretMicElement);
    warn.mockRestore();
  });
});

describe('presets', () => {
  it('cannot be modified in place', () => {
    expect(Object.isFrozen(MIC_PRESETS)).toBe(true);
    expect(Object.isFrozen(MIC_PRESETS.glass)).toBe(true);
    expect({ ...MIC_PRESETS.glass, visual: 'bars' }.visual).toBe('bars');
  });
});
