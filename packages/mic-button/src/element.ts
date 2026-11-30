import { OPTION_KEYS, attributeName, readAttributes, readOptions, resolveStyle, warnOnce } from './options';
import { MIC_PRESETS, isPresetName } from './presets';
import {
  MIC_STATES,
  type MicLabels,
  type MicLevel,
  type MicPresetName,
  type MicState,
  type MicStateInput,
  type MicStyle,
  type MicTheme,
  type MicToggleDetail,
  type MicToggleEvent,
  type MicVariant,
  type ResolvedStyle,
} from './types';
import { RibbonRenderer } from './variants/ribbon';

const STYLE = `
:host {
  display: inline-block;
  position: relative;
  vertical-align: middle;
  flex: none;
  contain: layout style;
  -webkit-tap-highlight-color: transparent;
}
:host([hidden]) { display: none; }
.wrap { position: absolute; inset: 0; }
canvas { position: absolute; pointer-events: none; }
button {
  all: unset;
  position: absolute;
  top: 0;
  left: 0;
  width: 100%;
  height: 100%;
  box-sizing: border-box;
  border-radius: 9999px;
  cursor: pointer;
  z-index: 1;
  touch-action: manipulation;
}
button.end { left: auto; right: 0; }
button.center { left: 50%; transform: translateX(-50%); }
button:disabled { cursor: default; }
button:focus-visible {
  outline: 2px solid var(--vocaret-mic-focus, var(--vocaret-mic-accent, #4b55f2));
  outline-offset: 3px;
}
button.dark:focus-visible {
  outline-color: var(--vocaret-mic-focus, var(--vocaret-mic-accent, #6f7bff));
}
.sr {
  position: absolute; width: 1px; height: 1px; margin: -1px; padding: 0;
  overflow: hidden; clip: rect(0 0 0 0); clip-path: inset(50%); white-space: nowrap; border: 0;
}
@media (forced-colors: active) {
  /* The canvas draws in system colours; the button stays transparent over it. */
  button:focus-visible { outline-color: Highlight; }
}
`;

/** English defaults for every string (`labels` overrides them per key). */
export const MIC_DEFAULT_LABELS: Readonly<MicLabels> = Object.freeze({
  label: 'Dictate',
  idle: '',
  listening: 'Listening',
  speech: 'Hearing speech',
  finalizing: 'Transcribing',
  error: 'Microphone error',
  disabled: 'Unavailable',
  started: 'Listening',
  stopped: 'Stopped',
});

/** Coarse phases that are announced; listening and speech are one phase. */
type Phase = 'idle' | 'recording' | 'finalizing' | 'error' | 'disabled';
/** The engine's states for a take that is over: the button is idle then. */
const isClosingState = (s: string): boolean => s === 'finished' || s === 'cancelled';

const phaseOf = (s: MicState): Phase =>
  s === 'listening' || s === 'speech' ? 'recording' : (s as Exclude<MicState, 'listening' | 'speech'>);

const Base = (typeof HTMLElement !== 'undefined' ? HTMLElement : class {}) as typeof HTMLElement;

/** Accessor properties a page may have set before the element was defined. */
const UPGRADE_PROPS = ['options', 'labels', 'state', 'level', 'disabled', 'label', 'preset', 'variant', 'size', 'theme'] as const;

/** Events of `<vocaret-mic>`: the element's own `toggle` replaces the native ToggleEvent. */
export type VocaretMicEventMap = Omit<HTMLElementEventMap, 'toggle'> & { toggle: MicToggleEvent };

/**
 * `<vocaret-mic>`: an audio-reactive dictation toggle.
 *
 * Every visual option is settable three ways, highest precedence first:
 * the `options` JS property (or `setOptions()`), HTML attributes (`accent`,
 * `bar-count`, ...), then CSS custom properties (`--vocaret-mic-accent`, ...)
 * inherited from ancestors. `preset` sits below all three. See `OPTION_KEYS`.
 *
 * Also: `state`, `label`, `labels`, `disabled`, `level`. Fires `toggle`
 * (`MicToggleEvent`, does not bubble) on click / Space / Enter.
 */
export class VocaretMicElement extends Base {
  static observedAttributes = ['variant', 'preset', 'state', 'disabled', 'label', 'dir', ...OPTION_KEYS.map(attributeName)];

  private root: ShadowRoot;
  private wrap: HTMLDivElement;
  private btn: HTMLButtonElement;
  /** Described-by text: the current state, including listening vs speech. */
  private status: HTMLSpanElement;
  /** Polite live region: coarse transitions only. */
  private live: HTMLSpanElement;
  private sizeStyle: HTMLStyleElement;
  private renderer: RibbonRenderer | null = null;
  private lastLevel: MicLevel | null = null;
  private js: MicStyle = {};
  private strings: Partial<MicLabels> = {};
  /** Last announced phase; null until connected (the initial state is not announced). */
  private phase: Phase | null = null;
  private upgraded = false;

  constructor() {
    super();
    this.root = this.attachShadow({ mode: 'open', delegatesFocus: true });
    const style = document.createElement('style');
    style.textContent = STYLE;
    this.sizeStyle = document.createElement('style');
    this.wrap = document.createElement('div');
    this.wrap.className = 'wrap';
    this.btn = document.createElement('button');
    this.btn.type = 'button';
    this.btn.setAttribute('part', 'button');
    this.status = document.createElement('span');
    this.status.className = 'sr';
    this.status.id = 'status';
    this.btn.setAttribute('aria-describedby', 'status');
    this.live = document.createElement('span');
    this.live.className = 'sr';
    this.live.setAttribute('role', 'status');
    this.live.setAttribute('aria-live', 'polite');
    this.live.setAttribute('aria-atomic', 'true');
    this.wrap.append(this.btn, this.status, this.live);
    this.root.append(style, this.sizeStyle, this.wrap);

    this.btn.addEventListener('click', this.onClick);
    this.btn.addEventListener('pointerenter', () => this.renderer?.setHover(true));
    this.btn.addEventListener('pointerleave', () => {
      this.renderer?.setHover(false);
      this.renderer?.setPressed(false);
    });
    this.btn.addEventListener('pointerdown', () => {
      if (!this.btn.disabled) this.renderer?.setPressed(true);
    });
    this.btn.addEventListener('pointerup', () => this.renderer?.setPressed(false));
    this.btn.addEventListener('pointercancel', () => this.renderer?.setPressed(false));
    this.btn.addEventListener('keydown', (e) => {
      if ((e.key === ' ' || e.key === 'Enter') && !e.repeat) this.renderer?.setPressed(true);
    });
    this.btn.addEventListener('keyup', () => this.renderer?.setPressed(false));
    this.btn.addEventListener('blur', () => this.renderer?.setPressed(false));
    this.applyAria();
    this.afterStyle();
  }

  // ------------------------------------------------------------- properties

  /** Always `'ribbon'`. `aura` and `halo` are retired. */
  get variant(): MicVariant {
    return 'ribbon';
  }
  set variant(v: MicVariant) {
    this.setAttribute('variant', v);
  }

  /** Preset bundle name (see `MIC_PRESETS`). Unknown names warn once and render `default`. */
  get preset(): MicPresetName {
    const p = this.getAttribute('preset');
    return isPresetName(p) ? p : 'default';
  }
  set preset(p: MicPresetName) {
    this.setAttribute('preset', p);
  }

  /** The JS options layer (highest precedence). A copy is returned; assigning replaces the layer. */
  get options(): MicStyle {
    return { ...this.js };
  }
  set options(o: MicStyle | null | undefined) {
    this.js = o ? { ...o } : {};
    this.restyle();
  }

  /** Merge options into the JS layer. A key set to `undefined` is removed. */
  setOptions(o: MicStyle): void {
    const next: Record<string, unknown> = { ...this.js };
    for (const [k, v] of Object.entries(o)) {
      if (v === undefined) delete next[k];
      else next[k] = v;
    }
    this.js = next as MicStyle;
    this.restyle();
  }

  /**
   * Localised strings (accessible name, status texts, announcements). Set a
   * partial object; unset keys use `MIC_DEFAULT_LABELS`. Reading returns
   * the complete set in effect. The `label` attribute wins over `labels.label`.
   */
  get labels(): MicLabels {
    return { ...MIC_DEFAULT_LABELS, ...this.strings };
  }
  set labels(l: Partial<MicLabels> | null | undefined) {
    const next: Partial<MicLabels> = {};
    if (l) {
      for (const k of Object.keys(MIC_DEFAULT_LABELS) as (keyof MicLabels)[]) {
        if (typeof l[k] === 'string') next[k] = l[k];
      }
    }
    this.strings = next;
    this.applyAria();
  }

  /** The effective (resolved) style. Named so it does not shadow HTMLElement.style. */
  get resolvedStyle(): ResolvedStyle {
    return this.current();
  }

  get state(): MicState {
    const s = this.getAttribute('state') as MicState;
    return MIC_STATES.includes(s) ? s : 'idle';
  }
  /** Also takes the engine's `finished` and `cancelled`: the button is idle then. */
  set state(s: MicStateInput) {
    this.setAttribute('state', isClosingState(s) ? 'idle' : s);
  }

  /** Button height in px (resolved; set with the `size` attribute or option). */
  get size(): number {
    return this.current().size;
  }
  set size(px: number) {
    this.setAttribute('size', String(px));
  }

  /** The `disabled` attribute. `disabled="false"` counts as not disabled: React 18 writes a false boolean prop that way. */
  get disabled(): boolean {
    const v = this.getAttribute('disabled');
    return v !== null && v !== 'false';
  }
  set disabled(v: boolean) {
    this.toggleAttribute('disabled', !!v);
  }

  /** Accessible name: the `label` attribute, else `labels.label`, else "Dictate". */
  get label(): string {
    return this.getAttribute('label') || this.strings.label || MIC_DEFAULT_LABELS.label;
  }
  set label(v: string) {
    this.setAttribute('label', v);
  }

  get theme(): MicTheme {
    return this.current().theme;
  }
  set theme(t: MicTheme) {
    this.setAttribute('theme', t);
  }

  /** Last level passed in. Setting it is the same as `setLevel()`; null means silence. */
  get level(): MicLevel | null {
    return this.lastLevel;
  }
  set level(l: MicLevel | null) {
    if (l) {
      this.setLevel(l);
      return;
    }
    this.lastLevel = null;
    this.renderer?.setLevel({ rms: 0, peak: 0, speechProb: 0, bands: [] });
  }

  /** Cheap per-frame update; values are copied, the object may be reused. */
  setLevel(level: MicLevel): void {
    this.lastLevel = level;
    this.renderer?.setLevel(level);
  }

  /** Re-read `--vocaret-mic-*` custom properties, e.g. after an ancestor's class changes. */
  refreshTheme(): void {
    this.restyle();
  }

  // -------------------------------------------------------------- lifecycle

  connectedCallback() {
    this.upgradeProperties();
    this.mountRenderer();
    this.phase = phaseOf(this.effectiveState());
  }

  /**
   * A value assigned before the element was defined (a framework rendering
   * `<vocaret-mic>` before the import ran) is an own property that hides the
   * accessor, so it never reached the renderer. Re-assign it through the
   * setter. Done here, not in the constructor: the setters write attributes.
   */
  private upgradeProperties() {
    if (this.upgraded) return;
    this.upgraded = true;
    const self = this as unknown as Record<string, unknown>;
    for (const k of UPGRADE_PROPS) {
      if (!Object.prototype.hasOwnProperty.call(this, k)) continue;
      const v = self[k];
      delete self[k];
      self[k] = v;
    }
  }

  disconnectedCallback() {
    this.renderer?.destroy();
    this.renderer = null;
    this.phase = null;
    this.live.textContent = '';
  }

  attributeChangedCallback(name: string, oldV: string | null, newV: string | null) {
    if (oldV === newV) return;
    try {
      switch (name) {
        case 'variant':
          if (newV !== null && newV !== 'ribbon') {
            warnOnce(`variant:${newV}`, `variant="${newV}" is retired; rendering the ribbon. Use visual="..." to pick a visualisation.`);
          }
          break;
        case 'state':
          if (newV !== null && !MIC_STATES.includes(newV as MicState) && !isClosingState(newV)) {
            warnOnce(`state:${newV}`, `state="${newV}" ignored: expected ${MIC_STATES.join(' | ')}. Treated as idle.`);
          }
          this.onStateChange();
          break;
        case 'disabled':
          this.onStateChange();
          break;
        case 'label':
          this.applyAria();
          break;
        case 'dir':
          this.renderer?.setDirection(this.direction());
          break;
        case 'preset':
          if (newV !== null && !isPresetName(newV)) {
            warnOnce(`preset:${newV}`, `preset="${newV}" ignored: expected ${Object.keys(MIC_PRESETS).join(' | ')}. Using default.`);
          }
          this.restyle();
          break;
        default:
          // Every option attribute.
          this.restyle();
      }
    } catch (err) {
      warnOnce('attributeChanged', `attribute "${name}" could not be applied: ${String(err)}`);
    }
  }

  // -------------------------------------------------------------- internals

  private effectiveState(): MicState {
    return this.disabled ? 'disabled' : this.state;
  }

  private onStateChange() {
    const s = this.effectiveState();
    this.renderer?.setState(s);
    this.applyAria();
    this.announce(s);
  }

  /**
   * Announce coarse transitions through the polite live region: a take
   * started, transcribing, back to idle, error. The listening <-> speech
   * flips (every pause while dictating) and becoming disabled are not announced.
   */
  private announce(s: MicState) {
    if (this.phase === null) return;
    const prev = this.phase;
    const next = phaseOf(s);
    this.phase = next;
    if (next === prev) return;
    const L = this.labels;
    let msg = '';
    if (next === 'recording') msg = L.started;
    else if (next === 'finalizing') msg = L.finalizing;
    else if (next === 'error') msg = L.error;
    else if (next === 'idle' && prev !== 'disabled') msg = L.stopped;
    if (msg) this.live.textContent = msg;
  }

  private current(): ResolvedStyle {
    const live = this.renderer?.style;
    if (live) return live;
    return resolveStyle({ js: readOptions(this.js), attrs: readAttributes(this), preset: MIC_PRESETS[this.preset] });
  }

  private restyle(): void {
    if (this.renderer) this.renderer.setStyle({ js: readOptions(this.js), attrs: readAttributes(this), preset: this.preset });
    else this.afterStyle();
  }

  private direction(): 'ltr' | 'rtl' {
    return getComputedStyle(this).direction === 'rtl' ? 'rtl' : 'ltr';
  }

  private mountRenderer() {
    if (!this.isConnected) return;
    this.renderer?.destroy();
    this.renderer = null;
    this.btn.style.width = '';
    this.btn.classList.remove('end', 'center');
    const r = new RibbonRenderer();
    this.renderer = r; // assigned before mount: mount() reports the style via onChange
    r.setState(this.effectiveState());
    r.mount(this.wrap, {
      preset: this.preset,
      js: readOptions(this.js),
      attrs: readAttributes(this),
      direction: this.direction(),
      onExtent: this.onExtent,
      onChange: this.afterStyle,
    });
    if (this.lastLevel) r.setLevel(this.lastLevel);
    this.applyAria();
  }

  /** Apply the resolved style to the host and the hit area. */
  private afterStyle = (): void => {
    const s = this.current();
    this.sizeStyle.textContent = `:host{width:${s.size}px;height:${s.size}px}`;
    this.btn.style.borderRadius = `${Math.min(1, Math.max(0, s.radius)) * (s.size / 2)}px`;
    this.btn.classList.toggle('dark', this.renderer?.dark ?? false);
  };

  private onExtent = (width: number, anchor: 'left' | 'right' | 'center') => {
    const s = this.btn.style;
    s.width = Math.abs(width - this.size) < 0.5 ? '' : `${width.toFixed(1)}px`;
    this.btn.classList.toggle('end', anchor === 'right');
    this.btn.classList.toggle('center', anchor === 'center');
  };

  private applyAria() {
    const s = this.effectiveState();
    const b = this.btn;
    b.disabled = s === 'disabled';
    b.setAttribute('aria-label', this.label);
    b.setAttribute('aria-pressed', s === 'listening' || s === 'speech' ? 'true' : 'false');
    if (s === 'finalizing') b.setAttribute('aria-busy', 'true');
    else b.removeAttribute('aria-busy');
    this.status.textContent = this.labels[s];
  }

  private onClick = () => {
    const state = this.effectiveState();
    if (state === 'disabled') return;
    const detail: MicToggleDetail = { on: state === 'idle' || state === 'error', state };
    // Not bubbling: `toggle` is also the native <details>/popover event, and
    // ancestors listening for that one must not see every mic click.
    this.dispatchEvent(new CustomEvent<MicToggleDetail>('toggle', { bubbles: false, composed: false, detail }));
  };
}

// Typed listeners: `el.addEventListener('toggle', (e) => e.detail.on)`.
export interface VocaretMicElement {
  addEventListener<K extends keyof VocaretMicEventMap>(
    type: K,
    listener: (this: VocaretMicElement, ev: VocaretMicEventMap[K]) => unknown,
    options?: boolean | AddEventListenerOptions,
  ): void;
  addEventListener(type: string, listener: EventListenerOrEventListenerObject, options?: boolean | AddEventListenerOptions): void;
  removeEventListener<K extends keyof VocaretMicEventMap>(
    type: K,
    listener: (this: VocaretMicElement, ev: VocaretMicEventMap[K]) => unknown,
    options?: boolean | EventListenerOptions,
  ): void;
  removeEventListener(type: string, listener: EventListenerOrEventListenerObject, options?: boolean | EventListenerOptions): void;
}

declare global {
  interface HTMLElementTagNameMap {
    'vocaret-mic': VocaretMicElement;
  }
}

/**
 * Register the element (idempotent). Warns when the tag is already taken by
 * another class, typically a second copy of this package on the page.
 */
export function defineVocaretMic(tag = 'vocaret-mic'): void {
  if (typeof customElements === 'undefined') return;
  const existing = customElements.get(tag);
  if (!existing) {
    customElements.define(tag, class extends VocaretMicElement {});
    return;
  }
  if (existing !== VocaretMicElement && !(existing.prototype instanceof VocaretMicElement)) {
    warnOnce(
      `define:${tag}`,
      `<${tag}> is already defined by another class (two copies of @vocaret/mic-button?). ` +
        'Elements use the first definition; dedupe the package so one copy registers the tag.',
    );
  }
}
