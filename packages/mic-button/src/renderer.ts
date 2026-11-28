import { buildPalette, domColourResolver, forcedPalette, prefersDark, type Palette } from './color';
import { readCustomProperties, resolveStyle, warnOnce } from './options';
import { approach, clamp, Spring } from './motion';
import { MIC_PRESETS, isPresetName } from './presets';
import { drawReduced } from './reduced';
import type { CanvasBox, MicLevel, MicState, MicVariant, RendererOptions, ResolvedStyle, StyleLayers } from './types';

const STATES: readonly MicState[] = ['idle', 'listening', 'speech', 'finalizing', 'error', 'disabled'];
const isActive = (s: MicState) => s === 'listening' || s === 'speech' || s === 'finalizing';
const isRecording = (s: MicState) => s === 'listening' || s === 'speech';
/** Backing-store budget: 4 Mi device pixels (16 MB). Larger canvases render at a lower scale. */
const MAX_DEVICE_PIXELS = 4 * 1024 * 1024;

/** Smoothed per-frame values handed to a variant's draw(). Reused, never reallocated. */
export interface Frame {
  /** Seconds of animated time (only advances while the loop runs). */
  t: number;
  dt: number;
  /** Button diameter / radius, CSS px. */
  S: number;
  R: number;
  pal: Palette;
  /** `fill: 'flat'` is in effect: no gradients anywhere. */
  flat: boolean;
  /** `forced-colors: active`: system colours only, no shadow, glow or gradients. */
  forced: boolean;
  /** Reduced motion is in effect. */
  reduced: boolean;
  /** Eased state weights, each 0..1, summing to ~1. */
  idle: number;
  listening: number;
  speech: number;
  finalizing: number;
  error: number;
  disabled: number;
  /** listening + speech + finalizing */
  active: number;
  /** listening + speech (recording, not yet finalizing) */
  live: number;
  /** Speech intensity: speech weight scaled by speech probability. */
  voice: number;
  hover: number;
  press: number;
  /** Seconds since the error state was entered; large when not in error. */
  errAge: number;
  /** Horizontal shake offset (error), CSS px. */
  shake: number;
  rms: number;
  peak: number;
  prob: number;
  bands: Float32Array;
}

interface Layout {
  w: number;
  h: number;
  /** Button centre inside the canvas, CSS px. */
  cx: number;
  cy: number;
}

/**
 * Shared machinery for the renderers: canvas + DPR handling, style resolution
 * (JS > attributes > CSS custom properties > preset > defaults), a single rAF
 * loop that runs only while something moves and the canvas is visible, level
 * interpolation (so 20-30 Hz input still looks fluid at 60+ fps) and eased
 * state weights (so state changes cross-fade instead of cutting).
 */
export abstract class MicRenderer {
  abstract readonly variant: MicVariant;

  canvas: HTMLCanvasElement | null = null;
  protected ctx: CanvasRenderingContext2D | null = null;
  protected opts: RendererOptions = {};
  protected layers: StyleLayers = {};
  /** Resolved style (valid once mounted). */
  protected res!: ResolvedStyle;
  protected S = 40;
  /** Device pixels per CSS px of the backing store (devicePixelRatio, capped for very large canvases). */
  protected dpr = 1;
  protected pal!: Palette;
  /** Forced-colours palettes (null when forced colours are off). */
  private forcedPal: { normal: Palette; disabled: Palette } | null = null;
  private readonly resolveColour = domColourResolver(() => this.canvas);
  protected reduced = false;
  protected dir: 'ltr' | 'rtl' = 'ltr';
  protected state: MicState = 'idle';
  protected stateAge = 0;
  protected errAge = 99;

  private readonly target = { rms: 0, peak: 0, prob: 0, bands: new Float64Array(8) };
  protected readonly f: Frame;
  private readonly hoverS = new Spring(0);
  private readonly pressS = new Spring(0);
  private hoverT = 0;
  private pressT = 0;

  private raf = 0;
  private last = 0;
  private frameMs = 1000 / 60;
  private onScreen = true;
  private pageVisible = true;
  private ownsCanvas = false;
  /** mount() made the container `position: relative`; destroy() undoes it. */
  private positioned: HTMLElement | null = null;
  private host: Element | null = null;
  private layoutBox: Layout = { w: 0, h: 0, cx: 0, cy: 0 };
  private opacity = 1;
  private io: IntersectionObserver | null = null;
  private mqMotion: MediaQueryList | null = null;
  private mqDpr: MediaQueryList | null = null;
  private mqDark: MediaQueryList | null = null;
  private mqForced: MediaQueryList | null = null;

  constructor() {
    this.f = {
      t: 0, dt: 0, S: 40, R: 20, pal: null as unknown as Palette, flat: false, forced: false, reduced: false,
      idle: 1, listening: 0, speech: 0, finalizing: 0, error: 0, disabled: 0,
      active: 0, live: 0, voice: 0, hover: 0, press: 0, errAge: 99, shake: 0,
      rms: 0, peak: 0, prob: 0, bands: new Float32Array(8),
    };
  }

  /** Canvas size and button-centre for diameter S (uses the resolved style). */
  protected abstract layout(S: number): Layout;
  protected abstract draw(ctx: CanvasRenderingContext2D, f: Frame): void;
  /** Return true while variant-owned animation (springs etc.) is still moving. */
  protected busy(): boolean {
    return false;
  }
  /** Reduced-motion rendering; variants may override. */
  protected drawReduced(ctx: CanvasRenderingContext2D, f: Frame): void {
    drawReduced(ctx, f);
  }
  /** Called when the resolved style changes (before the canvas is resized). */
  protected onStyle(): void {}
  /** Called when a take starts (the state enters listening/speech from anything else). */
  protected onTake(): void {}
  /** Called when the loop goes to sleep because nothing moves any more. */
  protected onSettle(): void {}

  /**
   * Attach to a canvas (you position it using `box`) or to a container
   * element (a canvas is created inside it and positioned for you).
   */
  mount(target: HTMLCanvasElement | HTMLElement, options: RendererOptions = {}): this {
    if (this.canvas) this.destroy();
    this.opts = { autoPause: true, ...options };
    this.layers = { js: options.js, attrs: options.attrs, preset: options.preset };
    if (target instanceof HTMLCanvasElement) {
      this.canvas = target;
      this.ownsCanvas = false;
      this.host = target.parentElement ?? target;
    } else {
      const c = document.createElement('canvas');
      c.setAttribute('aria-hidden', 'true');
      c.style.position = 'absolute';
      c.style.pointerEvents = 'none';
      if (getComputedStyle(target).position === 'static') {
        target.style.position = 'relative';
        this.positioned = target;
      }
      target.appendChild(c);
      this.canvas = c;
      this.ownsCanvas = true;
      this.host = target;
    }
    this.ctx = this.canvas.getContext('2d');
    this.dir = options.direction ?? (getComputedStyle(this.host).direction === 'rtl' ? 'rtl' : 'ltr');
    if (typeof matchMedia !== 'undefined') {
      this.mqMotion = matchMedia('(prefers-reduced-motion: reduce)');
      this.mqMotion.addEventListener('change', this.onMotionPref);
      this.mqDark = matchMedia('(prefers-color-scheme: dark)');
      this.mqDark.addEventListener('change', this.onScheme);
      this.mqForced = matchMedia('(forced-colors: active)');
      this.mqForced.addEventListener('change', this.onMotionPref);
    }
    if (this.opts.autoPause && typeof IntersectionObserver !== 'undefined') {
      this.io = new IntersectionObserver((entries) => {
        const e = entries[entries.length - 1];
        this.onScreen = e.isIntersecting;
        if (this.onScreen) this.wake();
        else this.halt();
      });
      this.io.observe(this.canvas);
    }
    if (this.opts.autoPause && typeof document !== 'undefined') {
      document.addEventListener('visibilitychange', this.onPageVis);
      this.pageVisible = document.visibilityState !== 'hidden';
    }
    this.applyStyle();
    return this;
  }

  /**
   * Replace the style layers (JS options, attributes, preset). All three are
   * replaced: a layer left out is cleared, so pass again what should stay.
   * CSS custom properties are re-read from the host at the same time.
   */
  setStyle(layers: StyleLayers): void {
    this.layers = { js: layers.js, attrs: layers.attrs, preset: layers.preset };
    this.applyStyle();
  }

  /** Re-read `--parlance-mic-*` custom properties (e.g. after an ancestor's class changes). */
  refresh(): void {
    this.applyStyle();
  }

  /** The resolved style in effect. */
  get style(): ResolvedStyle {
    return this.res;
  }

  /** True when the palette is dark (renderers and hosts use this for contrast). */
  get dark(): boolean {
    return this.pal?.dark ?? false;
  }

  /** The canvas' size and offset relative to the button box (for hosts that position it). */
  get box(): CanvasBox {
    const b = this.layoutBox;
    return { width: b.w, height: b.h, left: this.S / 2 - b.cx, top: this.S / 2 - b.cy };
  }

  get currentState(): MicState {
    return this.state;
  }

  /** Feed a level snapshot and/or state. Cheap; call every frame. */
  update(level?: MicLevel | null, state?: MicState): void {
    if (level) this.setLevel(level);
    if (state) this.setState(state);
  }

  setLevel(l: MicLevel): void {
    const t = this.target;
    let changed = false;
    const put = (cur: number, v: number) => {
      if (cur !== v) changed = true;
      return v;
    };
    t.rms = put(t.rms, num(l.rms));
    t.peak = put(t.peak, num(l.peak));
    t.prob = put(t.prob, num(l.speechProb));
    const b = l.bands;
    for (let i = 0; i < 8; i++) t.bands[i] = put(t.bands[i], b ? num(b[i]) : 0);
    // An unchanged level does not wake a sleeping loop (a static picture under reduced motion).
    if (changed && isActive(this.state)) this.wake();
  }

  setState(s: MicState): void {
    if (!STATES.includes(s)) {
      warnOnce(`state:${String(s)}`, `state "${String(s)}" ignored: expected ${STATES.join(' | ')}.`);
      return;
    }
    if (s === this.state) return;
    const prev = this.state;
    this.state = s;
    this.stateAge = 0;
    if (s === 'error') this.errAge = 0;
    if (isRecording(s) && !isRecording(prev)) this.onTake();
    this.wake();
  }

  /** Writing direction for `expand: 'start' | 'end'`. */
  setDirection(dir: 'ltr' | 'rtl'): void {
    if (dir === this.dir) return;
    this.dir = dir;
    this.resize();
  }

  setHover(on: boolean): void {
    this.hoverT = on ? 1 : 0;
    this.wake();
  }

  setPressed(on: boolean): void {
    this.pressT = on ? 1 : 0;
    this.wake();
  }

  destroy(): void {
    this.halt();
    this.io?.disconnect();
    this.io = null;
    this.mqMotion?.removeEventListener('change', this.onMotionPref);
    this.mqForced?.removeEventListener('change', this.onMotionPref);
    this.mqDpr?.removeEventListener('change', this.onDpr);
    this.mqDark?.removeEventListener('change', this.onScheme);
    this.mqMotion = this.mqDpr = this.mqDark = this.mqForced = null;
    if (typeof document !== 'undefined') document.removeEventListener('visibilitychange', this.onPageVis);
    if (this.ownsCanvas) this.canvas?.remove();
    else if (this.canvas && this.ctx) this.ctx.clearRect(0, 0, this.canvas.width, this.canvas.height);
    if (this.positioned) this.positioned.style.position = '';
    this.positioned = null;
    this.canvas = null;
    this.ctx = null;
    this.host = null;
  }

  // ---------------------------------------------------------------- internals

  /** Inline-start growth: `expand` plus the icon side decide it. */
  protected get growsToStart(): boolean {
    const r = this.res;
    return r.iconSide === 'auto' ? r.expand !== 'end' : r.iconSide === 'end';
  }

  protected get growsLeft(): boolean {
    // A physical side is taken literally: no writing direction, no icon-side.
    if (this.res.expand === 'left') return true;
    if (this.res.expand === 'right') return false;
    return this.growsToStart === (this.dir === 'ltr');
  }

  /** Report a footprint change (the pill). */
  protected extent(width: number, anchor: 'left' | 'right' | 'center') {
    this.opts.onExtent?.(width, anchor);
  }

  private applyStyle() {
    if (!this.host || !this.canvas) return;
    const preset = this.layers.preset;
    if (preset !== undefined && !isPresetName(preset)) {
      warnOnce(`preset:${String(preset)}`, `preset "${String(preset)}" ignored: expected ${Object.keys(MIC_PRESETS).join(' | ')}.`);
    }
    let res = resolveStyle({
      js: this.layers.js,
      attrs: this.layers.attrs,
      css: readCustomProperties(this.host),
      preset: isPresetName(preset) ? MIC_PRESETS[preset] : undefined,
    });
    const forced = !!this.mqForced?.matches;
    if (forced) {
      // High contrast: system colours, one solid fill, a visible edge, no effects.
      res = { ...res, fill: 'flat', shadow: 0, glow: 0, surfaceOpacity: 1, borderWidth: Math.max(1, res.borderWidth) };
      this.forcedPal = { normal: forcedPalette(this.resolveColour, false), disabled: forcedPalette(this.resolveColour, true) };
    } else {
      this.forcedPal = null;
    }
    this.res = res;
    this.S = res.size;
    this.frameMs = 1000 / res.fps;
    this.pal = this.forcedPal ? this.forcedPal.normal : buildPalette(res, prefersDark(), this.resolveColour);
    this.f.flat = res.fill === 'flat';
    this.f.forced = forced;
    const m = res.motion;
    this.reduced = m === 'reduce' ? true : m === 'full' ? false : !!this.mqMotion?.matches;
    this.f.reduced = this.reduced;
    this.onStyle();
    this.resize();
    this.opts.onChange?.();
  }

  /** Re-measure the canvas (size, DPR, anchor) and repaint. */
  protected resize() {
    const c = this.canvas;
    if (!c || !this.res) return;
    const dpr = Math.min(3, Math.max(1, typeof devicePixelRatio === 'number' ? devicePixelRatio : 1));
    const L = this.layout(this.S);
    this.layoutBox = L;
    // Very large buttons (size 256, stretch 6, DPR 3 is ~32 MB) render at a lower scale.
    const area = Math.max(1, L.w * L.h);
    this.dpr = area * dpr * dpr > MAX_DEVICE_PIXELS ? Math.max(1, Math.sqrt(MAX_DEVICE_PIXELS / area)) : dpr;
    const w = Math.round(L.w * this.dpr);
    const h = Math.round(L.h * this.dpr);
    if (c.width !== w) c.width = w;
    if (c.height !== h) c.height = h;
    c.style.width = `${L.w}px`;
    c.style.height = `${L.h}px`;
    if (this.ownsCanvas) {
      c.style.left = `${this.S / 2 - L.cx}px`;
      c.style.top = `${this.S / 2 - L.cy}px`;
    }
    this.mqDpr?.removeEventListener('change', this.onDpr);
    if (typeof matchMedia !== 'undefined') {
      this.mqDpr = matchMedia(`(resolution: ${dpr}dppx)`);
      this.mqDpr.addEventListener('change', this.onDpr);
    }
    this.opts.onLayout?.(this.box);
    this.paint();
  }

  /** Draw one frame now (no time advance) and resume the loop if needed. */
  private paint() {
    this.f.dt = 0;
    this.render();
    this.wake();
  }

  private onDpr = () => this.resize();
  private onMotionPref = () => this.applyStyle();
  private onScheme = () => {
    if (this.res?.theme === 'auto') this.applyStyle();
  };
  private onPageVis = () => {
    this.pageVisible = document.visibilityState !== 'hidden';
    if (this.pageVisible) this.wake();
    else this.halt();
  };

  protected wake() {
    if (!this.ctx || this.raf || !this.onScreen || !this.pageVisible) return;
    this.raf = requestAnimationFrame(this.tick);
  }

  /** Paused while hidden/off-screen: on return, jump to the current state instead of replaying a stale transition. */
  private stale = false;

  private halt() {
    if (this.raf) this.stale = true;
    if (this.raf) cancelAnimationFrame(this.raf);
    this.raf = 0;
    this.last = 0;
  }

  private tick = (now: number) => {
    this.raf = 0;
    // Frame-rate cap: skip frames that arrive too early. The 60% tolerance keeps a
    // 60 Hz cap at 60 on 60/120/144 Hz displays (it renders every 2nd frame on 144 Hz).
    if (this.last && now - this.last < this.frameMs * 0.6) {
      this.raf = requestAnimationFrame(this.tick);
      return;
    }
    const dt = this.last ? Math.min(0.05, Math.max(0.0005, (now - this.last) / 1000)) : 1 / 60;
    this.last = now;
    if (this.stale) {
      this.stale = false;
      this.snapWeights();
    }
    this.advance(dt);
    this.render();
    if (this.moving()) this.raf = requestAnimationFrame(this.tick);
    else {
      this.last = 0;
      this.onSettle();
    }
  };

  private advance(dt: number) {
    const f = this.f;
    const s = this.state;
    f.dt = dt;
    f.t += dt;
    this.stateAge += dt;
    if (s === 'error') this.errAge = this.stateAge;

    // Level interpolation: asymmetric (fast attack, softer release), so a
    // host feeding 20-30 Hz still produces continuous motion.
    const t = this.target;
    const gate = this.gate();
    const env = (cur: number, tgt: number, ta: number, tr: number) => approach(cur, tgt, dt, tgt > cur ? ta : tr);
    f.rms = env(f.rms, t.rms * gate, 0.045, 0.16);
    f.peak = env(f.peak, t.peak * gate, 0.03, 0.3);
    f.prob = env(f.prob, t.prob * (gate > 0.5 ? 1 : 0), 0.08, 0.25);
    for (let i = 0; i < 8; i++) f.bands[i] = env(f.bands[i], t.bands[i] * gate, 0.04, 0.14);

    const tau = this.reduced ? 0.07 : 0.15;
    f.idle = approach(f.idle, s === 'idle' ? 1 : 0, dt, tau);
    f.listening = approach(f.listening, s === 'listening' ? 1 : 0, dt, tau);
    f.speech = approach(f.speech, s === 'speech' ? 1 : 0, dt, tau * 0.8);
    f.finalizing = approach(f.finalizing, s === 'finalizing' ? 1 : 0, dt, tau);
    f.error = approach(f.error, s === 'error' ? 1 : 0, dt, tau * 0.6);
    f.disabled = approach(f.disabled, s === 'disabled' ? 1 : 0, dt, tau);
    f.hover = this.hoverS.step(this.hoverT, dt, 260, 30);
    f.press = this.pressS.step(this.pressT, dt, 520, 34);
  }

  private snapWeights() {
    const f = this.f;
    const s = this.state;
    f.idle = s === 'idle' ? 1 : 0;
    f.listening = s === 'listening' ? 1 : 0;
    f.speech = s === 'speech' ? 1 : 0;
    f.finalizing = s === 'finalizing' ? 1 : 0;
    f.error = s === 'error' ? 1 : 0;
    f.disabled = s === 'disabled' ? 1 : 0;
    this.onSnap();
  }

  /** Variants snap their own springs to the current state. */
  protected onSnap(): void {}

  private derive() {
    const f = this.f;
    f.S = this.S;
    f.R = this.S / 2;
    f.pal = this.forcedPal && this.state === 'disabled' ? this.forcedPal.disabled : this.pal;
    f.active = f.listening + f.speech + f.finalizing;
    f.live = f.listening + f.speech;
    f.voice = clamp(f.speech * (0.3 + 0.7 * f.prob) + f.listening * 0.15 * f.prob);
    f.errAge = this.state === 'error' ? this.errAge : 99;
    const ea = f.errAge;
    f.shake = !this.reduced && ea < 0.7 ? f.R * 0.14 * Math.sin(ea * Math.PI * 2 * 6.5) * Math.exp(-ea * 6.5) : 0;
  }

  private render() {
    const ctx = this.ctx;
    const c = this.canvas;
    if (!ctx || !c || !this.res) return;
    this.derive();
    const L = this.layoutBox;
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.clearRect(0, 0, c.width, c.height);
    ctx.setTransform(this.dpr, 0, 0, this.dpr, this.dpr * L.cx, this.dpr * L.cy);
    ctx.globalAlpha = 1;
    ctx.globalCompositeOperation = 'source-over';
    if (this.reduced) this.drawReduced(ctx, this.f);
    else this.draw(ctx, this.f);
    // Disabled fades the whole button; forced colours draw it in GrayText instead.
    const op = this.f.forced ? 1 : 1 - 0.55 * this.f.disabled;
    if (Math.abs(op - this.opacity) > 0.004) {
      this.opacity = op;
      c.style.opacity = op > 0.995 ? '' : op.toFixed(3);
    }
  }

  /**
   * Whether the next frame can differ from this one. With full motion an
   * active state always animates. Otherwise the picture is static once the
   * state weights, the level and the springs have settled, and the loop
   * sleeps (a changed level or state wakes it).
   */
  private moving(): boolean {
    const s = this.state;
    if (isActive(s) && !this.reduced) return true;
    const f = this.f;
    const near = (v: number, tgt: number) => Math.abs(v - tgt) < 0.002;
    const is = (k: MicState) => (s === k ? 1 : 0);
    if (!near(f.idle, is('idle')) || !near(f.error, is('error')) || !near(f.disabled, is('disabled'))) return true;
    if (!near(f.listening, is('listening')) || !near(f.speech, is('speech')) || !near(f.finalizing, is('finalizing'))) return true;
    const t = this.target;
    const gate = this.gate();
    if (!near(f.rms, t.rms * gate) || !near(f.peak, t.peak * gate) || !near(f.prob, t.prob * (gate > 0.5 ? 1 : 0))) return true;
    for (let i = 0; i < 8; i++) if (!near(f.bands[i], t.bands[i] * gate)) return true;
    if (!this.hoverS.settled(this.hoverT) || !this.pressS.settled(this.pressT)) return true;
    if (s === 'error' && this.stateAge < 0.9 && !this.reduced) return true;
    return this.busy();
  }

  /** How much of the level reaches the picture in the current state. */
  private gate(): number {
    const s = this.state;
    return s === 'listening' || s === 'speech' ? 1 : s === 'finalizing' ? 0.35 : 0;
  }
}

const num = (v: unknown) => {
  const n = typeof v === 'number' ? v : 0;
  return n > 0 ? (n < 1 ? n : 1) : 0;
};
