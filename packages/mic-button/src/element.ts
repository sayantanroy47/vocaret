import { OPTION_KEYS, attributeName, readAttributes, readOptions, resolveStyle, warnOnce } from './options';
import { MIC_PRESETS, isPresetName } from './presets';
import { MIC_STATES, type MicLevel, type MicPresetName, type MicState, type MicStyle, type MicTheme, type MicVariant, type ResolvedStyle } from './types';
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
  outline: 2px solid var(--parlance-mic-focus, var(--parlance-mic-accent, #4b55f2));
  outline-offset: 3px;
}
button.dark:focus-visible {
  outline-color: var(--parlance-mic-focus, var(--parlance-mic-accent, #6f7bff));
}
.sr {
  position: absolute; width: 1px; height: 1px; margin: -1px; padding: 0;
  overflow: hidden; clip: rect(0 0 0 0); clip-path: inset(50%); white-space: nowrap; border: 0;
}
@media (forced-colors: active) {
  button { border: 1px solid ButtonText; }
  button[aria-pressed="true"] { background: Highlight; }
}
`;

const STATUS: Record<MicState, string> = {
  idle: '',
  listening: 'Listening',
  speech: 'Hearing speech',
  finalizing: 'Transcribing',
  error: 'Microphone error',
  disabled: 'Unavailable',
};

const Base = (typeof HTMLElement !== 'undefined' ? HTMLElement : class {}) as typeof HTMLElement;

/** Accessor properties a page may have set before the element was defined. */
const UPGRADE_PROPS = ['options', 'state', 'level', 'disabled', 'label', 'preset', 'variant', 'size', 'theme'] as const;

/**
 * `<parlance-mic>`: an audio-reactive dictation toggle.
 *
 * Every visual option is settable three ways, highest precedence first:
 * the `options` JS property (or `setOptions()`), HTML attributes (`accent`,
 * `bar-count`, ...), then CSS custom properties (`--parlance-mic-accent`, ...)
 * inherited from ancestors. `preset` sits below all three. See `OPTION_KEYS`.
 *
 * Also: `state`, `label`, `disabled`, `level`. Fires `toggle` (bubbles,
 * composed) on click / Space / Enter.
 */
export class ParlanceMicElement extends Base {
  static observedAttributes = ['variant', 'preset', 'state', 'disabled', 'label', 'dir', ...OPTION_KEYS.map(attributeName)];

  private root: ShadowRoot;
  private wrap: HTMLDivElement;
  private btn: HTMLButtonElement;
  private status: HTMLSpanElement;
  private sizeStyle: HTMLStyleElement;
  private renderer: RibbonRenderer | null = null;
  private lastLevel: MicLevel | null = null;
  private js: MicStyle = {};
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
    this.wrap.append(this.btn, this.status);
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

  /** Preset bundle name (see `MIC_PRESETS`). */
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

  /** The effective (resolved) style. Named so it does not shadow HTMLElement.style. */
  get resolvedStyle(): ResolvedStyle {
    return this.current();
  }

  get state(): MicState {
    const s = this.getAttribute('state') as MicState;
    return MIC_STATES.includes(s) ? s : 'idle';
  }
  set state(s: MicState) {
    this.setAttribute('state', s);
  }

  /** Button height in px (resolved; set with the `size` attribute or option). */
  get size(): number {
    return this.current().size;
  }
  set size(px: number) {
    this.setAttribute('size', String(px));
  }

  get disabled(): boolean {
    return this.hasAttribute('disabled');
  }
  set disabled(v: boolean) {
    this.toggleAttribute('disabled', !!v);
  }

  get label(): string {
    return this.getAttribute('label') || 'Dictate';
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

  /** Last level passed in. Setting it is the same as `setLevel()`. */
  get level(): MicLevel | null {
    return this.lastLevel;
  }
  set level(l: MicLevel | null) {
    if (l) this.setLevel(l);
  }

  /** Cheap per-frame update; values are copied, the object may be reused. */
  setLevel(level: MicLevel): void {
    this.lastLevel = level;
    this.renderer?.setLevel(level);
  }

  /** Re-read `--parlance-mic-*` custom properties, e.g. after an ancestor's class changes. */
  refreshTheme(): void {
    this.restyle();
  }

  // -------------------------------------------------------------- lifecycle

  connectedCallback() {
    this.upgradeProperties();
    this.mountRenderer();
  }

  /**
   * A value assigned before the element was defined (a framework rendering
   * `<parlance-mic>` before the import ran) is an own property that hides the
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
        case 'disabled':
          this.renderer?.setState(this.effectiveState());
          this.applyAria();
          break;
        case 'label':
          this.applyAria();
          break;
        case 'dir':
          this.renderer?.setDirection(this.direction());
          break;
        default:
          // `preset` and every option attribute.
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
    this.status.textContent = STATUS[s];
  }

  private onClick = () => {
    if (this.effectiveState() === 'disabled') return;
    this.dispatchEvent(new CustomEvent('toggle', { bubbles: true, composed: true, detail: { state: this.state } }));
  };
}

declare global {
  interface HTMLElementTagNameMap {
    'parlance-mic': ParlanceMicElement;
  }
}

/** Register the element (idempotent). */
export function defineParlanceMic(tag = 'parlance-mic'): void {
  if (typeof customElements === 'undefined') return;
  if (!customElements.get(tag)) customElements.define(tag, class extends ParlanceMicElement {});
}
