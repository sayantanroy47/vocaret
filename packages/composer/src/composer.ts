import { Draft, type DraftOptions, type Effect, type EngineEvent, type Span } from './draft';

export interface ComposerOptions extends DraftOptions {
  /** "Send it" was said: submit the draft. */
  onSend?: () => void;
  /** After every applied event: for a status line. */
  onEffect?: (effect: Effect) => void;
  /** Underlines and the suggestion popover. Default true. */
  suggestions?: boolean;
  /**
   * Add the built-in stylesheet for underlines and the popover. Default true.
   * Set false to style `.parlance-layer`, `.parlance-ul` (`.uncertain`,
   * `.corrected`) and `.parlance-pop` entirely yourself.
   */
  injectStyles?: boolean;
  /**
   * Build the popover yourself. Called when the pointer rests on an
   * underlined word; return an element (the composer adds it to the page,
   * positions it under the word with `position: fixed`, and removes it when
   * the pointer leaves both) or null for no popover. Use `ctx.choose` and
   * `ctx.dismiss` from its buttons.
   */
  renderSuggestions?: (ctx: SuggestionContext) => HTMLElement | null;
}

/** What `renderSuggestions` gets. */
export interface SuggestionContext {
  /** The underlined word: its text, kind, alternatives (best first) and confidence. */
  span: Span;
  /** Where the word is on screen. */
  rect: DOMRect;
  /** Replace the word with an alternative (or any text) and close the popover. */
  choose(text: string): void;
  /** Accept the word as it is: remove the underline and close the popover. */
  dismiss(): void;
  /** Close the popover. */
  close(): void;
}

const MIRROR_PROPS = [
  'direction', 'boxSizing', 'width', 'overflowX', 'overflowY',
  'borderTopWidth', 'borderRightWidth', 'borderBottomWidth', 'borderLeftWidth', 'borderStyle',
  'paddingTop', 'paddingRight', 'paddingBottom', 'paddingLeft',
  'fontStyle', 'fontVariant', 'fontWeight', 'fontStretch', 'fontSize', 'fontSizeAdjust', 'lineHeight', 'fontFamily',
  'fontFeatureSettings', 'fontKerning', 'textAlign', 'textTransform', 'textIndent', 'letterSpacing', 'wordSpacing', 'tabSize',
  'whiteSpace', 'wordBreak', 'overflowWrap',
] as const;

const CSS = `
.parlance-layer { position: fixed; pointer-events: none; overflow: hidden; z-index: 2147483000; }
.parlance-ul { position: absolute; height: 0; border-bottom: 2px solid; border-radius: 1px; opacity: .85; }
.parlance-ul.uncertain { border-bottom-style: dotted; border-color: var(--parlance-uncertain, #d4880f); }
.parlance-ul.corrected { border-color: var(--parlance-corrected, #3b78e7); opacity: .6; }
.parlance-pop { position: fixed; z-index: 2147483001; pointer-events: auto; display: flex; flex-wrap: wrap; align-items: center; gap: 4px;
  max-width: 360px; padding: 6px; border-radius: 10px; font: 13px/1.3 system-ui, sans-serif;
  background: var(--parlance-pop-bg, #fff); color: var(--parlance-pop-ink, #1c1c1a);
  border: 1px solid var(--parlance-pop-line, #ddd); box-shadow: 0 6px 24px rgba(0,0,0,.16); }
.parlance-pop .why { width: 100%; font-size: 11px; opacity: .65; padding: 0 4px 2px; }
.parlance-pop button { font: inherit; cursor: pointer; border: 1px solid transparent; border-radius: 7px; padding: 4px 8px;
  background: var(--parlance-pop-chip, #f1f3f6); color: inherit; }
.parlance-pop button:hover, .parlance-pop button:focus-visible { border-color: var(--parlance-corrected, #3b78e7); outline: none; }
.parlance-pop button.keep { background: none; opacity: .7; }
@media (prefers-color-scheme: dark) {
  .parlance-pop { background: var(--parlance-pop-bg, #23232a); color: var(--parlance-pop-ink, #ececf0);
    border-color: var(--parlance-pop-line, #3a3a44); }
  .parlance-pop button { background: var(--parlance-pop-chip, #31313a); }
  .parlance-pop button.keep { background: none; }
}`;

let cssInjected = false;
function injectCss() {
  if (cssInjected || typeof document === 'undefined') return;
  cssInjected = true;
  const style = document.createElement('style');
  style.dataset.parlance = 'composer';
  style.textContent = CSS;
  document.head.appendChild(style);
}

/**
 * Binds a `<textarea>` to the engine: the take's text appears at the caret
 * as the user speaks, voice commands edit the draft ("Replace X with Y.",
 * "New line.", "Make that a list.", "Scratch that.", "Send it."), and words
 * the engine was unsure of or rewrote are underlined; hovering one offers
 * what was heard or sound-alike vocabulary terms.
 *
 * ```ts
 * const composer = new Composer(textarea, { vocabulary: () => terms, onSend });
 * // once per take, when the mic turns on (toggle fires on every click):
 * mic.addEventListener('toggle', (e) => { if (e.detail.state === 'idle') composer.startTake(); });
 * engine.onEvent = (e) => composer.handle(e);   // partial / final / finished events
 * ```
 */
export class Composer {
  readonly draft: Draft;
  private readonly el: HTMLTextAreaElement;
  private readonly opts: ComposerOptions;
  private layer: HTMLDivElement | null = null;
  private pop: HTMLElement | null = null;
  private popSpan: number | null = null;
  private mirror: HTMLDivElement | null = null;
  private raf = 0;
  /** True while write() dispatches its own input event. */
  private writing = false;
  private hideTimer: ReturnType<typeof setTimeout> | null = null;
  private readonly cleanup: (() => void)[] = [];

  constructor(textarea: HTMLTextAreaElement, opts: ComposerOptions = {}) {
    this.el = textarea;
    this.opts = opts;
    this.draft = new Draft(textarea.value, opts);
    if (opts.suggestions !== false) {
      if (opts.injectStyles !== false) injectCss();
      this.layer = document.createElement('div');
      this.layer.className = 'parlance-layer';
      this.layer.setAttribute('aria-hidden', 'true');
      // Layout is inline so it works without the stylesheet; the look is in CSS.
      Object.assign(this.layer.style, { position: 'fixed', pointerEvents: 'none', overflow: 'hidden' });
      document.body.appendChild(this.layer);
    }
    const onInput = () => {
      // Not our own event: after `el.value = ...` the selection sits at the
      // end, and reading it here would move the draft's caret there.
      if (this.writing) return;
      this.draft.setText(this.el.value, this.el.selectionStart ?? this.el.value.length);
      this.schedule();
    };
    const onSelect = () => {
      if (!this.draft.takeActive) this.draft.caret = this.el.selectionStart ?? this.draft.caret;
    };
    const onScroll = () => {
      this.hidePop(); // it is positioned for where the word was
      this.schedule();
    };
    const onKey = (e: KeyboardEvent) => {
      if (e.key === 'Escape' && this.pop) this.hidePop();
    };
    const onMove = (e: MouseEvent) => this.hover(e.clientX, e.clientY);
    const onLeave = () => this.hidePopSoon();
    this.on(this.el, 'input', onInput);
    this.on(this.el, 'select', onSelect);
    this.on(this.el, 'keyup', onSelect);
    this.on(this.el, 'mouseup', onSelect);
    this.on(this.el, 'scroll', onScroll);
    this.on(this.el, 'mousemove', onMove as EventListener);
    this.on(this.el, 'mouseleave', onLeave);
    this.on(window, 'resize', onScroll);
    this.on(window, 'scroll', onScroll, true);
    this.on(window, 'keydown', onKey as EventListener, true);
  }

  private on(t: EventTarget, type: string, fn: EventListener, capture = false) {
    t.addEventListener(type, fn, capture);
    this.cleanup.push(() => t.removeEventListener(type, fn, capture));
  }

  /** The mic turned on: dictation goes at the caret (replacing a selection). */
  startTake(): void {
    this.sync();
    // The textarea's selection is the truth for where dictation goes, also
    // when the field lost focus to the mic button.
    const start = this.el.selectionStart;
    if (start !== null) this.draft.caret = Math.min(start, this.draft.value.length);
    this.draft.startTake(this.el.selectionEnd ?? this.draft.caret);
    this.write();
  }

  /** One engine event (partial, final, finished, cancelled; others are ignored). */
  handle(ev: EngineEvent): Effect {
    this.sync();
    const effect = this.draft.handle(ev);
    this.write();
    if (effect.send) this.opts.onSend?.();
    if (effect.command || effect.send) this.opts.onEffect?.(effect);
    return effect;
  }

  /** Pick up edits the host made to the textarea without an input event. */
  private sync() {
    if (this.el.value !== this.draft.value) this.draft.setText(this.el.value, this.el.selectionStart ?? this.el.value.length);
  }

  private write() {
    const { value, caret } = this.draft;
    if (this.el.value !== value) {
      this.el.value = value;
      // Frameworks that control the field listen for input events.
      this.writing = true;
      try {
        this.el.dispatchEvent(new Event('input', { bubbles: true }));
      } finally {
        this.writing = false;
      }
    }
    if (document.activeElement === this.el || this.draft.takeActive) this.el.setSelectionRange(caret, caret);
    this.schedule();
  }

  /* --------------------------- underlines --------------------------- */

  private schedule() {
    if (!this.layer || this.raf) return;
    this.raf = requestAnimationFrame(() => {
      this.raf = 0;
      this.paint();
    });
  }

  private paint() {
    const layer = this.layer;
    if (!layer) return;
    const r = this.el.getBoundingClientRect();
    Object.assign(layer.style, { left: `${r.left}px`, top: `${r.top}px`, width: `${r.width}px`, height: `${r.height}px` });
    layer.textContent = '';
    for (const s of this.draft.liveSpans()) {
      for (const rect of this.rects(s.start, s.end)) {
        const u = document.createElement('div');
        u.className = `parlance-ul ${s.kind}`;
        Object.assign(u.style, {
          position: 'absolute',
          left: `${rect.left - r.left}px`,
          top: `${rect.bottom - r.top - 1}px`,
          width: `${rect.width}px`,
        });
        layer.appendChild(u);
      }
    }
  }

  /** Viewport rectangles of [start, end) in the textarea, through a hidden mirror. */
  private rects(start: number, end: number): DOMRect[] {
    const el = this.el;
    if (!el.isConnected || start >= end) return [];
    if (!this.mirror) {
      this.mirror = document.createElement('div');
      this.mirror.setAttribute('aria-hidden', 'true');
      document.body.appendChild(this.mirror);
    }
    const r = el.getBoundingClientRect();
    const cs = getComputedStyle(el);
    const st = this.mirror.style;
    for (const p of MIRROR_PROPS) (st as any)[p] = (cs as any)[p];
    Object.assign(st, {
      position: 'fixed',
      visibility: 'hidden',
      pointerEvents: 'none',
      left: `${r.left}px`,
      top: `${r.top}px`,
      height: 'auto',
      margin: '0',
      overflow: 'hidden',
      whiteSpace: 'pre-wrap',
      overflowWrap: cs.overflowWrap || 'break-word',
    });
    const sb = el.offsetWidth - el.clientWidth - parseFloat(cs.borderLeftWidth) - parseFloat(cs.borderRightWidth);
    if (sb > 0) st.paddingRight = `${parseFloat(cs.paddingRight) + sb}px`;
    const v = el.value;
    this.mirror.textContent = '';
    this.mirror.append(document.createTextNode(v.slice(0, start)));
    const span = document.createElement('span');
    span.textContent = v.slice(start, end);
    this.mirror.append(span, document.createTextNode(v.slice(end) || '​'));
    const out: DOMRect[] = [];
    for (const rect of Array.from(span.getClientRects())) {
      const top = rect.top - el.scrollTop;
      if (top + rect.height < r.top || top > r.bottom) continue; // scrolled out
      out.push(new DOMRect(rect.left - el.scrollLeft, top, rect.width, rect.height));
    }
    return out;
  }

  /* ---------------------------- popover ----------------------------- */

  private hover(x: number, y: number) {
    if (!this.layer) return;
    for (const s of this.draft.liveSpans()) {
      for (const rect of this.rects(s.start, s.end)) {
        if (x >= rect.left - 2 && x <= rect.right + 2 && y >= rect.top - 2 && y <= rect.bottom + 4) {
          if (this.popSpan !== s.id) this.showPop(s, rect);
          this.cancelHide();
          return;
        }
      }
    }
    this.hidePopSoon();
  }

  private showPop(s: Span, rect: DOMRect) {
    this.hidePop();
    const close = () => this.hidePop();
    const ctx: SuggestionContext = {
      span: { ...s, alternatives: [...s.alternatives] },
      rect,
      choose: (text: string) => {
        this.sync();
        this.draft.choose(s.id, text);
        this.write();
        close();
      },
      dismiss: () => {
        this.draft.dismiss(s.id);
        close();
        this.schedule();
      },
      close,
    };
    const pop = this.opts.renderSuggestions ? this.opts.renderSuggestions(ctx) : defaultPopover(ctx);
    this.popSpan = s.id; // even without a popover: do not ask again while the pointer stays on the word
    if (!pop) return;
    pop.style.position = 'fixed';
    pop.style.pointerEvents = 'auto';
    pop.addEventListener('mouseenter', () => this.cancelHide());
    pop.addEventListener('mouseleave', () => this.hidePopSoon());
    document.body.appendChild(pop);
    const pw = pop.offsetWidth;
    const left = Math.max(8, Math.min(rect.left, window.innerWidth - pw - 8));
    const below = rect.bottom + 6;
    const top = below + pop.offsetHeight > window.innerHeight - 8 ? rect.top - pop.offsetHeight - 6 : below;
    Object.assign(pop.style, { left: `${left}px`, top: `${top}px` });
    this.pop = pop;
  }

  private cancelHide() {
    if (this.hideTimer) clearTimeout(this.hideTimer);
    this.hideTimer = null;
  }

  private hidePopSoon() {
    if (this.popSpan === null || this.hideTimer) return;
    this.hideTimer = setTimeout(() => this.hidePop(), 250);
  }

  private hidePop() {
    this.cancelHide();
    this.pop?.remove();
    this.pop = null;
    this.popSpan = null;
  }

  destroy(): void {
    this.cleanup.forEach((f) => f());
    cancelAnimationFrame(this.raf);
    this.hidePop();
    this.layer?.remove();
    this.mirror?.remove();
    this.layer = null; // write() and schedule() are inert from here on
    this.mirror = null;
    this.raf = 0;
  }
}

/** The built-in popover: why the word is marked, its alternatives, and keep. */
function defaultPopover(ctx: SuggestionContext): HTMLElement {
  const { span: s } = ctx;
  const pop = document.createElement('div');
  pop.className = 'parlance-pop';
  pop.setAttribute('role', 'menu');
  const why = document.createElement('div');
  why.className = 'why';
  why.textContent =
    s.kind === 'corrected'
      ? 'Changed from what was heard'
      : `Not sure${s.confidence ? ` (${Math.round(s.confidence * 100)}%)` : ''}${s.alternatives.length ? '. Did you mean' : ''}`;
  pop.append(why);
  const button = (label: string, onClick: () => void, cls = '') => {
    const b = document.createElement('button');
    b.type = 'button';
    b.textContent = label;
    b.setAttribute('role', 'menuitem');
    if (cls) b.className = cls;
    b.addEventListener('mousedown', (e) => e.preventDefault()); // keep the textarea's focus and caret
    b.addEventListener('click', onClick);
    pop.append(b);
  };
  for (const alt of s.alternatives) button(alt, () => ctx.choose(alt));
  button(`Keep “${s.text}”`, () => ctx.dismiss(), 'keep');
  return pop;
}
