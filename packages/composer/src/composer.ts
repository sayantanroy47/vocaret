import { Draft, type DraftOptions, type Effect, type EngineEvent, type Span } from './draft';
import { placePopover, type Rect } from './place';
import { diffEdit, mergeEdits } from './text';

export interface ComposerOptions extends DraftOptions {
  /** "Send it" was said: submit the draft. */
  onSend?: () => void;
  /** After every applied event: for a status line. */
  onEffect?: (effect: Effect) => void;
  /** Underlines and the suggestion popover. Default true. */
  suggestions?: boolean;
  /**
   * Mark the live take's unsettled tail (the words the engine may still
   * change) with `.vocaret-live` boxes. Default true.
   */
  liveTail?: boolean;
  /**
   * Add the built-in stylesheet. Default true. Set false to style
   * `.vocaret-ul` (`.uncertain`, `.corrected`, `.active`), `.vocaret-live`
   * and `.vocaret-pop` entirely yourself; layout and placement stay.
   */
  injectStyles?: boolean;
  /**
   * The keyboard shortcut that opens the suggestion for the underlined word
   * at or before the caret: `'Mod+.'` (default; Cmd on macOS, Ctrl
   * elsewhere), any `'Ctrl+Shift+K'`-style string, a predicate, or false.
   */
  shortcut?: string | false | ((e: KeyboardEvent) => boolean);
  /** Text of the built-in popover, e.g. to translate it. */
  labels?: Partial<SuggestionLabels>;
  /**
   * Build the popover yourself. Called when the pointer rests on an
   * underlined word or the shortcut is pressed; return an element or null
   * for no popover. The composer places it next to the word (flipping and
   * clamping to the viewport, following scroll), and closes it on Escape, an
   * outside click, or when the word scrolls out of view. Use `ctx.choose` and
   * `ctx.dismiss` from its buttons.
   */
  renderSuggestions?: (ctx: SuggestionContext) => HTMLElement | null;
}

/** The built-in popover's text. */
export interface SuggestionLabels {
  /** Accessible name of the menu. Default `Suggestions for “word”`. */
  menu(span: Span): string;
  /** The line saying why the word is marked. */
  reason(span: Span): string;
  /** The item that keeps the word. Default `Keep “word”`. */
  keep(span: Span): string;
}

/** What `renderSuggestions` gets. */
export interface SuggestionContext {
  /** The underlined word: its text, kind, alternatives (best first) and confidence. */
  span: Span;
  /** Where the word is on screen. */
  rect: DOMRect;
  /** How it was opened. With `'keyboard'` the composer moves focus to its first item and returns it to the textarea on close. */
  via: 'pointer' | 'keyboard';
  /** Replace the word with an alternative (or any text) and close the popover. */
  choose(text: string): void;
  /** Accept the word as it is: remove the underline and close the popover. */
  dismiss(): void;
  /** Close the popover. */
  close(): void;
}

/** A word inside a sentence of another direction (Arabic in English): isolated, so the quotes stay put. */
const iso = (w: string) => `⁨${w}⁩`;

const DEFAULT_LABELS: SuggestionLabels = {
  menu: (s) => `Suggestions for “${iso(s.text)}”`,
  reason: (s) =>
    s.kind === 'corrected'
      ? 'Changed from what was heard'
      : `Not sure${s.confidence ? ` (${Math.round(s.confidence * 100)}%)` : ''}${s.alternatives.length ? '. Did you mean' : ''}`,
  keep: (s) => `Keep “${iso(s.text)}”`,
};

/** Copied from the textarea to the measuring mirror. */
const MIRROR_PROPS = [
  'direction', 'unicodeBidi', 'borderTopWidth', 'borderRightWidth', 'borderBottomWidth', 'borderLeftWidth',
  'paddingTop', 'paddingRight', 'paddingBottom', 'paddingLeft',
  'fontStyle', 'fontVariant', 'fontWeight', 'fontStretch', 'fontSize', 'fontSizeAdjust', 'lineHeight', 'fontFamily',
  'fontFeatureSettings', 'fontVariationSettings', 'fontKerning', 'fontVariantLigatures', 'fontOpticalSizing', 'textRendering',
  'textAlign', 'textTransform', 'textIndent', 'letterSpacing', 'wordSpacing', 'tabSize', 'wordBreak', 'overflowWrap', 'hyphens',
] as const;

const CSS = `@layer vocaret {
.vocaret-layer {
  --_uncertain: var(--vocaret-uncertain, oklch(0.66 0.15 62));
  --_corrected: var(--vocaret-corrected, color-mix(in oklab, currentColor 36%, transparent));
  --_live: var(--vocaret-live, color-mix(in oklab, currentColor 9%, transparent));
  --_ul: var(--vocaret-underline-offset, 0px);
}
.vocaret-layer[data-scheme="dark"] { --_uncertain: var(--vocaret-uncertain, oklch(0.80 0.13 78)); }
@media (prefers-color-scheme: dark) {
  .vocaret-layer:not([data-scheme]) { --_uncertain: var(--vocaret-uncertain, oklch(0.80 0.13 78)); }
}
.vocaret-ul { border-radius: 3px; animation: vocaret-in .18s ease-out; transition: background-color .12s ease-out; }
.vocaret-ul.uncertain {
  background: linear-gradient(90deg, var(--_uncertain) 50%, transparent 0) left 0 bottom var(--_ul) / 4px 2px repeat-x;
}
.vocaret-ul.corrected {
  background: linear-gradient(var(--_corrected), var(--_corrected)) left 0 bottom var(--_ul) / 100% 1px no-repeat;
}
@media (min-resolution: 2dppx) {
  .vocaret-ul.uncertain {
    background: radial-gradient(circle closest-side, var(--_uncertain) 85%, transparent) left 0 bottom var(--_ul) / 4px 2px repeat-x;
  }
  .vocaret-ul.corrected {
    background: linear-gradient(var(--_corrected), var(--_corrected)) left 0 bottom var(--_ul) / 100% 1.5px no-repeat;
  }
}
.vocaret-ul.uncertain.active { background-color: color-mix(in oklab, var(--_uncertain) 18%, transparent); }
.vocaret-ul.corrected.active { background-color: color-mix(in oklab, currentColor 9%, transparent); }
.vocaret-live { border-radius: 3px; background: var(--_live); animation: vocaret-in .24s ease-out; }

.vocaret-pop {
  --_bg: var(--vocaret-pop-bg, oklch(0.995 0.001 265));
  --_ink: var(--vocaret-pop-ink, oklch(0.26 0.008 265));
  --_muted: var(--vocaret-pop-muted, color-mix(in oklab, var(--_ink) 64%, var(--_bg)));
  --_line: var(--vocaret-pop-line, color-mix(in oklab, var(--_ink) 14%, var(--_bg)));
  --_chip: var(--vocaret-pop-chip, color-mix(in oklab, var(--_ink) 6%, var(--_bg)));
  --_chip-hover: var(--vocaret-pop-chip-hover, color-mix(in oklab, var(--_ink) 11%, var(--_bg)));
  --_focus: var(--vocaret-focus, color-mix(in oklab, var(--_ink) 72%, var(--_bg)));
  --_shadow: var(--vocaret-pop-shadow, 0 1px 2px oklch(0 0 0 / .06), 0 8px 24px -8px oklch(0 0 0 / .22));
  box-sizing: border-box; display: flex; flex-direction: column; gap: 6px;
  min-width: 9rem; max-width: 22rem; padding: 6px;
  border: 1px solid var(--_line); border-radius: var(--vocaret-pop-radius, 8px);
  background: var(--_bg); color: var(--_ink); box-shadow: var(--_shadow);
  font: 400 13px/1.35 var(--vocaret-font, system-ui, -apple-system, "Segoe UI", Roboto, sans-serif);
  text-align: start; -webkit-font-smoothing: antialiased;
  animation: vocaret-pop-in .16s cubic-bezier(.16, 1, .3, 1);
}
[data-scheme="dark"] .vocaret-pop, .vocaret-pop[data-scheme="dark"] {
  --_bg: var(--vocaret-pop-bg, oklch(0.255 0.006 265));
  --_ink: var(--vocaret-pop-ink, oklch(0.94 0.004 265));
  --_shadow: var(--vocaret-pop-shadow, 0 1px 2px oklch(0 0 0 / .3), 0 10px 28px -8px oklch(0 0 0 / .6));
}
@media (prefers-color-scheme: dark) {
  :not([data-scheme]) > .vocaret-pop:not([data-scheme]) {
    --_bg: var(--vocaret-pop-bg, oklch(0.255 0.006 265));
    --_ink: var(--vocaret-pop-ink, oklch(0.94 0.004 265));
    --_shadow: var(--vocaret-pop-shadow, 0 1px 2px oklch(0 0 0 / .3), 0 10px 28px -8px oklch(0 0 0 / .6));
  }
}
.vocaret-pop[data-placement="above"] { --_shift: 4px; }
.vocaret-pop .why { display: flex; align-items: baseline; gap: 16px; padding: 1px 4px 0; font-size: 12px; color: var(--_muted); }
.vocaret-pop .hint { margin-inline-start: auto; font: inherit; font-size: 11px; letter-spacing: .02em; white-space: nowrap; }
.vocaret-pop .alts { display: flex; flex-wrap: wrap; gap: 4px; }
.vocaret-pop button {
  appearance: none; box-sizing: border-box; margin: 0; border: 0; min-height: 26px; padding: 3px 8px; border-radius: 5px;
  background: var(--_chip); color: inherit; font: inherit;
  font-family: var(--vocaret-word-font, var(--vocaret-textarea-font, var(--vocaret-font, system-ui, sans-serif)));
  text-align: start; overflow-wrap: anywhere; cursor: pointer;
  transition: background-color .12s ease-out, color .12s ease-out;
}
.vocaret-pop button:hover { background: var(--_chip-hover); }
.vocaret-pop button:active { background: color-mix(in oklab, var(--_ink) 17%, var(--_bg)); }
.vocaret-pop button:focus { outline: none; }
.vocaret-pop button:focus-visible { outline: 2px solid var(--_focus); outline-offset: 1px; }
.vocaret-pop button.keep { background: transparent; color: var(--_muted); font-family: inherit; }
.vocaret-pop button.keep:hover { background: var(--_chip); color: var(--_ink); }
.vocaret-pop-host[data-state="closing"] .vocaret-pop { animation: vocaret-pop-out .1s cubic-bezier(.4, 0, 1, 1) forwards; }

@keyframes vocaret-in { from { opacity: 0; } }
@keyframes vocaret-pop-in { from { opacity: 0; transform: translateY(var(--_shift, -4px)); } }
@keyframes vocaret-pop-out { to { opacity: 0; transform: translateY(var(--_shift, -4px)); } }
@media (prefers-reduced-motion: reduce) {
  .vocaret-ul, .vocaret-live, .vocaret-pop, .vocaret-pop-host[data-state="closing"] .vocaret-pop { animation: none; }
  .vocaret-ul, .vocaret-pop button { transition: none; }
}
@media (forced-colors: active) {
  .vocaret-layer .vocaret-ul, .vocaret-layer .vocaret-live { forced-color-adjust: none; background: none; }
  .vocaret-layer .vocaret-ul.uncertain { border-bottom: 2px dotted CanvasText; }
  .vocaret-layer .vocaret-ul.corrected { border-bottom: 1px solid GrayText; }
  .vocaret-layer .vocaret-ul.active { outline: 2px solid Highlight; outline-offset: 1px; }
  .vocaret-layer .vocaret-live { border-bottom: 1px dashed GrayText; border-radius: 0; }
  .vocaret-pop { border-color: CanvasText; box-shadow: none; }
  .vocaret-pop button, .vocaret-pop button.keep { border: 1px solid ButtonText; }
  .vocaret-pop button:focus-visible { outline-color: Highlight; }
}
}`;

type Root = Document | ShadowRoot;

const isShadow = (r: Node): r is ShadowRoot => r.nodeType === 11;

/** The document or shadow root the element is in (the element itself when it is not connected). */
function rootOf(el: Element): Root {
  const r = el.getRootNode();
  return isShadow(r) ? r : el.ownerDocument;
}

const injected = new WeakSet<Root>();
function injectCss(root: Root) {
  if (injected.has(root)) return;
  injected.add(root);
  const doc = isShadow(root) ? root.ownerDocument : root;
  // Another copy of the package may have added it already.
  if (root.querySelector('style[data-vocaret="composer"]')) return;
  const style = doc.createElement('style');
  style.dataset.vocaret = 'composer';
  style.textContent = CSS;
  // First, so the host's own layers come after ours.
  if (isShadow(root)) root.prepend(style);
  else (doc.head ?? doc.documentElement).prepend(style);
}

const frame = (f: () => void): number =>
  typeof requestAnimationFrame === 'function' ? requestAnimationFrame(f) : (setTimeout(f, 16) as unknown as number);
const cancelFrame = (id: number) => (typeof cancelAnimationFrame === 'function' ? cancelAnimationFrame(id) : clearTimeout(id));

interface Hit {
  span: Span;
  /** Viewport rectangles of the word's visible lines. */
  rects: DOMRect[];
}

interface OpenPopover {
  span: Span;
  via: 'pointer' | 'keyboard';
  host: HTMLElement;
  content: HTMLElement;
  /** Which of the word's line rectangles it is attached to. */
  anchor: number;
  /** The textarea's selection to restore on close (keyboard). */
  restore: [number, number] | null;
  offPointer: () => void;
}

let popoverIds = 0;

/**
 * Binds a `<textarea>` to the engine: the take's text appears at the caret
 * as the user speaks, voice commands edit the draft ("Replace X with Y.",
 * "New line.", "Make that a list.", "Scratch that.", "Send it."), and words
 * the engine was unsure of or rewrote are underlined; hovering one, or the
 * shortcut (Ctrl+. / Cmd+.), offers what was heard or sound-alike
 * vocabulary terms.
 *
 * ```ts
 * const composer = new Composer(textarea, { vocabulary: () => terms, onSend });
 * // once per take, when the mic turns on (toggle fires on every click):
 * mic.addEventListener('toggle', (e) => { if (e.detail.on) composer.startTake(); });
 * dictation.onEvent = (e) => composer.handle(e);   // your link to the engine: partial / final / finished events
 * ```
 */
export class Composer {
  readonly draft: Draft;
  private readonly el: HTMLTextAreaElement;
  private readonly opts: ComposerOptions;
  private readonly labels: SuggestionLabels;
  private readonly matchShortcut: ((e: KeyboardEvent) => boolean) | null;
  private readonly hint: string;
  private layer: HTMLDivElement | null = null;
  private mirror: HTMLDivElement | null = null;
  private mirrorText: Text | null = null;
  private range: Range | null = null;
  /** The mirror's copied styles are stale (resize, font load, attribute change). */
  private dirty = true;
  private cs: CSSStyleDeclaration | null = null;
  private clipAncestors: Element[] = [];
  /** Offset of the fixed layer's containing block from the viewport (a transformed ancestor). */
  private cb = { x: 0, y: 0 };
  private marks = new Map<string, HTMLElement>();
  private hits: Hit[] = [];
  /** The visible text area in viewport coordinates, as of the last paint. */
  private clip: Rect | null = null;
  private scheme: 'light' | 'dark' | null = null;
  private pop: OpenPopover | null = null;
  private closing = new Set<HTMLElement>();
  /** `renderSuggestions` returned null for this span: do not ask again while the pointer stays on it. */
  private noPop: number | null = null;
  private raf = 0;
  private hoverRaf = 0;
  private pointer: { x: number; y: number } | null = null;
  /** True while write() dispatches its own input event. */
  private writing = false;
  /** An IME composition is in progress: the textarea is not written to. */
  private composing = false;
  private compBase = '';
  private hideTimer: ReturnType<typeof setTimeout> | null = null;
  private observers: { disconnect(): void }[] = [];
  private shadowScroll: ShadowRoot | null = null;
  private destroyed = false;
  /** The last paint left out marks because something covers the textarea there. */
  private covered = false;
  /** The textarea and the shadow hosts it sits in (what `elementFromPoint` reports for it). */
  private selfChain: Element[] | null = null;
  /** The textarea's ancestors (through shadow hosts) when it was last looked at: a change means it was moved. */
  private placement: Node[] = [];
  private readonly cleanup: (() => void)[] = [];

  constructor(textarea: HTMLTextAreaElement, opts: ComposerOptions = {}) {
    this.el = textarea;
    this.opts = opts;
    this.labels = { ...DEFAULT_LABELS, ...opts.labels };
    this.draft = new Draft(textarea.value, opts);
    const nav = typeof navigator !== 'undefined' ? navigator : null;
    const mac = !!nav && /Mac|iPhone|iPad|iPod/.test(nav.platform || nav.userAgent);
    const sc = opts.shortcut ?? 'Mod+.';
    this.matchShortcut = sc === false || opts.suggestions === false ? null : typeof sc === 'function' ? sc : parseShortcut(sc, mac);
    this.hint = typeof sc === 'string' && this.matchShortcut ? shortcutLabel(sc, mac) : '';

    if (opts.suggestions !== false || opts.liveTail !== false) {
      const doc = textarea.ownerDocument;
      const layer = doc.createElement('div');
      layer.className = 'vocaret-layer';
      layer.setAttribute('aria-hidden', 'true');
      // Layout is inline so it works without the stylesheet; the look is in CSS.
      Object.assign(layer.style, {
        position: 'fixed',
        left: '0',
        top: '0',
        width: '0',
        height: '0',
        margin: '0',
        padding: '0',
        border: '0',
        pointerEvents: 'none',
        overflow: 'hidden',
        zIndex: 'var(--vocaret-layer-z, 2147483000)',
      });
      const mirror = doc.createElement('div');
      Object.assign(mirror.style, { position: 'absolute', left: '0', top: '0', margin: '0', visibility: 'hidden', pointerEvents: 'none' });
      this.mirrorText = doc.createTextNode('');
      mirror.append(this.mirrorText);
      layer.append(mirror);
      this.layer = layer;
      this.mirror = mirror;
      // Something can come to cover the textarea (a dialog, a menu), or it
      // can be moved to another place in the page, without any event reaching
      // the composer: look again a few times a second while there are marks
      // to draw, also ones that are left out now (covered, or clipped away).
      const watch = setInterval(() => {
        if ((this.marks.size || this.covered || this.draft.spans.length) && this.el.isConnected) this.schedule();
      }, 250);
      this.cleanup.push(() => clearInterval(watch));
    }

    const el = textarea;
    const win = el.ownerDocument.defaultView ?? window;
    const onInput = (e: Event) => {
      // Not our own event: after `el.value = ...` the selection sits at the
      // end, and reading it here would move the draft's caret there. During
      // an IME composition the text is the user's until it ends.
      if (this.writing || this.composing || (e as InputEvent).isComposing) return;
      this.draft.setText(el.value, el.selectionStart ?? el.value.length);
      this.schedule();
    };
    const onSelect = () => {
      if (!this.draft.takeActive && !this.composing) this.draft.caret = el.selectionStart ?? this.draft.caret;
    };
    const onScroll = () => this.schedule();
    const onResize = () => this.invalidate();
    const onKey = (e: KeyboardEvent) => this.onKey(e);
    const onMove = (e: MouseEvent) => {
      this.pointer = { x: e.clientX, y: e.clientY };
      if (!this.hoverRaf)
        this.hoverRaf = frame(() => {
          this.hoverRaf = 0;
          this.hover();
        });
    };
    const onLeave = () => {
      this.pointer = null;
      this.noPop = null;
      this.hideSoon();
    };
    const onCompStart = () => {
      if (this.composing) return;
      this.sync();
      this.composing = true;
      this.compBase = el.value;
      this.closePopover(false);
      this.schedule();
    };
    const onCompEnd = () => {
      if (!this.composing) return;
      this.composing = false;
      // Dictation changed the draft while the user composed: put both together.
      const { value, caret } = mergeEdits(this.compBase, this.draft.value, el.value);
      if (caret >= 0) this.draft.setText(value, caret);
      this.write();
    };
    this.on(el, 'input', onInput);
    this.on(el, 'select', onSelect);
    this.on(el, 'keyup', onSelect);
    this.on(el, 'mouseup', onSelect);
    this.on(el, 'scroll', onScroll);
    this.on(el, 'keydown', onKey as EventListener);
    this.on(el, 'mousemove', onMove as EventListener);
    this.on(el, 'mouseleave', onLeave);
    this.on(el, 'compositionstart', onCompStart);
    this.on(el, 'compositionend', onCompEnd);
    this.on(win, 'resize', onResize);
    this.on(win, 'scroll', onScroll, true);
    const fonts = el.ownerDocument.fonts as (FontFaceSet & EventTarget) | undefined;
    if (fonts?.addEventListener) this.on(fonts, 'loadingdone', onResize);
    if (this.layer) {
      if (typeof ResizeObserver === 'function') {
        const ro = new ResizeObserver(onResize);
        ro.observe(el);
        this.observers.push(ro);
      }
      if (typeof MutationObserver === 'function') {
        const mo = new MutationObserver(onResize);
        mo.observe(el, { attributes: true, attributeFilter: ['class', 'style', 'dir', 'wrap', 'cols', 'rows', 'lang'] });
        this.observers.push(mo);
      }
      this.schedule();
    }
  }

  private on(t: EventTarget, type: string, fn: EventListener, capture = false) {
    t.addEventListener(type, fn, capture);
    this.cleanup.push(() => t.removeEventListener(type, fn, capture));
  }

  /** The mic turned on: dictation goes at the caret (replacing a selection). */
  startTake(): void {
    if (this.composing) {
      this.draft.startTake();
      return;
    }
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
    const keep = this.userSelection();
    const effect = this.draft.handle(ev);
    this.write(keep);
    if (effect.send) this.opts.onSend?.();
    if (effect.command || effect.send) this.opts.onEffect?.(effect);
    return effect;
  }

  /**
   * Open the suggestion popover for the underlined word at or nearest before
   * the caret, with focus in it (what the shortcut does). False when there is
   * no such word.
   */
  openSuggestions(): boolean {
    if (!this.layer || this.opts.suggestions === false || this.composing || this.destroyed) return false;
    this.paint();
    const caret = this.el.selectionStart ?? this.draft.caret;
    let pick: Span | null = null;
    for (const s of this.draft.liveSpans()) {
      if (s.start <= caret && caret <= s.end) {
        pick = s;
        break;
      }
      if (s.end <= caret && (!pick || s.end > pick.end)) pick = s;
    }
    if (!pick) return false;
    let hit = this.hits.find((h) => h.span.id === pick.id);
    if (!hit) {
      this.reveal(pick);
      this.paint();
      hit = this.hits.find((h) => h.span.id === pick.id);
      if (!hit) return false;
    }
    const p = this.pop;
    if (p && p.span.id === pick.id) {
      // Already open from hovering: move into it.
      p.via = 'keyboard';
      p.restore = this.selection();
      this.cancelHide();
      this.focusItem(0);
      return true;
    }
    return this.show(hit.span, 0, 'keyboard');
  }

  /** Close the suggestion popover, if one is open. */
  closeSuggestions(): void {
    this.closePopover(this.pop?.via === 'keyboard');
  }

  /**
   * Measure again and redraw: after a style change that neither resizes the
   * textarea nor touches its attributes (a font swapped by an ancestor's class).
   */
  refresh(): void {
    this.invalidate();
  }

  /** Pick up edits the host made to the textarea without an input event. */
  private sync() {
    if (this.composing) return;
    if (this.el.value !== this.draft.value) this.draft.setText(this.el.value, this.el.selectionStart ?? this.el.value.length);
  }

  private isFocused(): boolean {
    return rootOf(this.el).activeElement === this.el;
  }

  private selection(): [number, number] {
    return [this.el.selectionStart ?? this.draft.caret, this.el.selectionEnd ?? this.draft.caret];
  }

  /**
   * During a take the caret follows the dictation for as long as it sits
   * where the take writes next. Once the user has put it somewhere else, or
   * selected something, it is theirs: this returns that selection, which
   * `write()` then keeps. Null while the caret is following.
   */
  private userSelection(): [number, number] | null {
    const at = this.draft.takeCaret;
    if (at === null || this.composing) return null;
    const [start, end] = this.selection();
    return start === end && start === at ? null : [start, end];
  }

  /** `keep`: a selection of the user's to preserve across the change (see `userSelection`). */
  private write(keep: [number, number] | null = null) {
    // Writing to a textarea during an IME composition cancels it.
    if (this.composing) return;
    const { value, caret } = this.draft;
    const old = this.el.value;
    if (old !== value) {
      this.el.value = value;
      // Frameworks that control the field listen for input events.
      this.writing = true;
      try {
        this.el.dispatchEvent(new Event('input', { bubbles: true }));
      } finally {
        this.writing = false;
      }
    }
    if (keep) {
      // Assigning `value` moved the selection to the end: put it back where
      // it was, shifted by what changed before it.
      const e = diffEdit(old, value);
      const map = (p: number) =>
        !e || p <= e.start ? p : p >= e.start + e.removed ? p + e.inserted - e.removed : e.start + e.inserted;
      this.el.setSelectionRange(map(keep[0]), map(keep[1]));
    } else if (this.isFocused() || this.draft.takeActive) this.el.setSelectionRange(caret, caret);
    this.schedule();
  }

  /* ----------------------------- layer ------------------------------ */

  private invalidate() {
    this.dirty = true;
    this.schedule();
  }

  private schedule() {
    if (!this.layer || this.raf || this.destroyed) return;
    this.raf = frame(() => {
      this.raf = 0;
      this.paint();
    });
  }

  /** Put the layer in the textarea's document or shadow root, with the stylesheet. */
  private mount(): boolean {
    const layer = this.layer;
    if (!layer || !this.el.isConnected) return false;
    const root = rootOf(this.el);
    const parent = isShadow(root) ? root : root.body;
    if (layer.parentNode !== parent) {
      parent.appendChild(layer);
      this.dirty = true;
    }
    // Moved to another place in the tree (also with one of its ancestors):
    // the ancestors that clip it and the elements that count as "itself" for
    // hit testing were worked out for the old place.
    let moved = false;
    let i = 0;
    for (let n: Node | null = this.el.parentNode; n; n = isShadow(n) ? n.host : n.parentNode) {
      if (this.placement[i] !== n) {
        this.placement[i] = n;
        moved = true;
      }
      i++;
    }
    if (moved || this.placement.length !== i) {
      this.placement.length = i;
      this.selfChain = null;
      this.dirty = true;
    }
    if (this.opts.injectStyles !== false) injectCss(root);
    if (isShadow(root) && this.shadowScroll !== root) {
      // Scroll events do not leave a shadow root.
      this.shadowScroll = root;
      this.on(root, 'scroll', () => this.schedule(), true);
    }
    return true;
  }

  /** Copy the textarea's text layout to the mirror (only when something changed). */
  private measureStyles() {
    const el = this.el;
    const cs = (this.cs ??= getComputedStyle(el));
    const st = this.mirror!.style as unknown as Record<string, string>;
    for (const p of MIRROR_PROPS) st[p] = (cs as unknown as Record<string, string>)[p];
    const bl = parseFloat(cs.borderLeftWidth) || 0;
    const br = parseFloat(cs.borderRightWidth) || 0;
    st.boxSizing = 'border-box';
    st.width = `${el.offsetWidth}px`;
    st.height = 'auto';
    st.borderStyle = 'solid';
    st.borderColor = 'transparent';
    st.overflow = 'hidden';
    st.whiteSpace = cs.whiteSpace === 'pre' || cs.whiteSpace === 'nowrap' ? 'pre' : 'pre-wrap';
    st.overflowWrap = cs.overflowWrap || 'break-word';
    // A scrollbar narrows the text area; it is on the left in some RTL layouts.
    const sb = el.offsetWidth - el.clientWidth - bl - br;
    if (sb > 0) {
      const left = Math.max(0, Math.min(sb, el.clientLeft - bl));
      st.paddingLeft = `${(parseFloat(cs.paddingLeft) || 0) + left}px`;
      st.paddingRight = `${(parseFloat(cs.paddingRight) || 0) + sb - left}px`;
    }
    // Ancestors that clip the textarea clip its underlines too.
    this.clipAncestors = [];
    let n: Node | null = el.parentNode;
    while (n) {
      if (isShadow(n)) n = n.host;
      else if (n.nodeType === 1) {
        const a = n as Element;
        const s = getComputedStyle(a);
        if (s.overflowX !== 'visible' || s.overflowY !== 'visible') this.clipAncestors.push(a);
        n = a.parentNode;
      } else n = null;
    }
    this.dirty = false;
  }

  /** Viewport rectangles of [start, end) of the textarea's text. */
  private measure(start: number, end: number): DOMRect[] {
    const text = this.mirrorText!;
    end = Math.min(end, text.length - 1);
    if (start >= end) return [];
    const range = (this.range ??= this.el.ownerDocument.createRange());
    if (typeof range.getClientRects !== 'function') return []; // jsdom
    range.setStart(text, start);
    range.setEnd(text, end);
    const out: DOMRect[] = [];
    const { scrollLeft, scrollTop } = this.el;
    for (const q of Array.from(range.getClientRects())) {
      if (q.width < 0.5) continue;
      out.push(new DOMRect(q.left - scrollLeft, q.top - scrollTop, q.width, q.height));
    }
    return out;
  }

  private visible(q: DOMRect): boolean {
    const c = this.clip;
    if (!c || !(q.right > c.left && q.left < c.right && q.bottom > c.top + 1 && q.top < c.bottom - 1)) return false;
    if (this.uncovered(q)) return true;
    this.covered = true;
    return false;
  }

  /**
   * False when something else is on top of the textarea at the rectangle: a
   * dialog, a menu, a drawer. The layer sits above the page so that no
   * stacking context of the host can hide it, which also puts it above
   * whatever covers the textarea; marks there are left out instead.
   * (`elementFromPoint` skips elements with `pointer-events: none`, so the
   * layer itself and decorative overlays do not count.)
   */
  private uncovered(q: DOMRect): boolean {
    const c = this.clip!;
    const doc = this.el.ownerDocument;
    if (typeof doc.elementFromPoint !== 'function') return true;
    // A point of the rectangle that is inside the visible text area.
    const x = Math.min(Math.max((q.left + q.right) / 2, c.left + 0.5), c.right - 0.5);
    const y = Math.min(Math.max((q.top + q.bottom) / 2, c.top + 0.5), c.bottom - 0.5);
    const at = doc.elementFromPoint(x, y);
    if (!at) return true;
    if (!this.selfChain) {
      this.selfChain = [];
      for (let n: Node | null = this.el; n; ) {
        if (n instanceof Element) this.selfChain.push(n);
        const root = n.getRootNode();
        n = root instanceof ShadowRoot ? root.host : null;
      }
    }
    if (this.selfChain.includes(at)) return true;
    // Our own popover (or the host's custom one) may sit on a mark.
    const pop = this.pop?.host;
    return !!pop && (pop === at || pop.contains(at));
  }

  private paint() {
    const layer = this.layer;
    const el = this.el;
    if (!layer || this.destroyed) return;
    if (!this.mount() || this.composing) {
      // During a composition the textarea holds text the draft has not seen yet.
      layer.style.visibility = 'hidden';
      this.hits = [];
      this.clip = null;
      // Also when the textarea left the document: its popover has nothing to point at.
      if (this.composing || !el.isConnected) this.closePopover(false);
      return;
    }
    this.sync();
    const r = el.getBoundingClientRect();
    if (this.dirty) this.measureStyles();
    const cs = this.cs!;
    // Underline and tail colours follow the textarea's text.
    if (layer.style.color !== cs.color) layer.style.color = cs.color;
    this.scheme = schemeOf(cs.color);
    if (this.scheme) layer.dataset.scheme = this.scheme;
    else delete layer.dataset.scheme;

    // The text area: the textarea's padding box, inside its clipping ancestors and the viewport.
    const doc = el.ownerDocument;
    let clip: Rect = { left: r.left + el.clientLeft, top: r.top + el.clientTop, right: 0, bottom: 0 };
    clip.right = clip.left + el.clientWidth;
    clip.bottom = clip.top + el.clientHeight;
    clip = intersect(clip, { left: 0, top: 0, right: doc.documentElement.clientWidth, bottom: doc.documentElement.clientHeight });
    for (const a of this.clipAncestors) {
      const ar = a.getBoundingClientRect();
      const left = ar.left + a.clientLeft;
      const top = ar.top + a.clientTop;
      clip = intersect(clip, { left, top, right: left + (a.clientWidth || ar.width), bottom: top + (a.clientHeight || ar.height) });
    }
    if (clip.right <= clip.left || clip.bottom <= clip.top || !r.width) {
      layer.style.visibility = 'hidden';
      this.hits = [];
      this.clip = null;
      if (this.pop) this.closePopover(this.popHasFocus());
      return;
    }
    this.clip = clip;
    const ls = layer.style;
    ls.visibility = '';
    ls.left = `${r.left - this.cb.x}px`;
    ls.top = `${r.top - this.cb.y}px`;
    ls.width = `${r.width}px`;
    ls.height = `${r.height}px`;
    ls.clipPath = `inset(${clip.top - r.top}px ${r.right - clip.right}px ${r.bottom - clip.bottom}px ${clip.left - r.left}px)`;
    // `position: fixed` is relative to a transformed ancestor's box, not the viewport.
    const lr = layer.getBoundingClientRect();
    if (Math.abs(lr.left - r.left) > 0.5 || Math.abs(lr.top - r.top) > 0.5) {
      this.cb = { x: this.cb.x + lr.left - r.left, y: this.cb.y + lr.top - r.top };
      ls.left = `${r.left - this.cb.x}px`;
      ls.top = `${r.top - this.cb.y}px`;
    }

    const text = el.value + '​';
    if (this.mirrorText!.data !== text) this.mirrorText!.data = text;

    const next = new Map<string, HTMLElement>();
    const put = (key: string, cls: string, q: DOMRect) => {
      let m = this.marks.get(key);
      if (!m) {
        m = doc.createElement('div');
        m.style.position = 'absolute';
        layer.appendChild(m);
      }
      if (m.className !== cls) m.className = cls;
      const s = m.style;
      s.left = `${q.left - r.left}px`;
      s.top = `${q.top - r.top}px`;
      s.width = `${q.width}px`;
      s.height = `${q.height}px`;
      next.set(key, m);
    };

    this.hits = [];
    this.covered = false;
    if (this.opts.suggestions !== false) {
      for (const s of this.draft.liveSpans()) {
        const rects = this.measure(s.start, s.end).filter((q) => this.visible(q));
        if (!rects.length) continue;
        this.hits.push({ span: s, rects });
        const cls = `vocaret-ul ${s.kind}${this.pop?.span.id === s.id ? ' active' : ''}`;
        rects.forEach((q, i) => put(`s${s.id}.${i}`, cls, q));
      }
    }
    const live = this.opts.liveTail !== false ? this.draft.liveRange() : null;
    if (live) {
      // The unsettled tail, without the spaces at its edges.
      const v = this.draft.value;
      let a = live.settled;
      let b = live.end;
      while (a < b && /\s/.test(v[a])) a++;
      while (b > a && /\s/.test(v[b - 1])) b--;
      this.measure(a, b)
        .filter((q) => this.visible(q))
        .forEach((q, i) => put(`l${i}`, 'vocaret-live', q));
    }
    for (const [k, m] of this.marks) if (!next.has(k)) m.remove();
    this.marks = next;

    // The popover follows its word, and closes when the word is gone or out of view.
    const p = this.pop;
    if (p) {
      const hit = this.hits.find((h) => h.span.id === p.span.id);
      if (!hit) this.closePopover(this.popHasFocus());
      else this.place(p, hit.rects[Math.min(p.anchor, hit.rects.length - 1)]);
    }
  }

  /** Scroll the textarea so the span is in view. */
  private reveal(s: Span) {
    const q = this.measure(s.start, s.end)[0];
    const c = this.clip;
    if (!q || !c) return;
    if (q.top < c.top) this.el.scrollTop -= c.top - q.top + 4;
    else if (q.bottom > c.bottom) this.el.scrollTop += q.bottom - c.bottom + 4;
  }

  /* ---------------------------- popover ----------------------------- */

  private hover() {
    const pt = this.pointer;
    const c = this.clip;
    if (!pt || !c || this.composing || this.pop?.via === 'keyboard') return;
    const { x, y } = pt;
    if (x >= c.left && x <= c.right && y >= c.top && y <= c.bottom) {
      for (const h of this.hits) {
        const i = h.rects.findIndex((q) => x >= q.left - 2 && x <= q.right + 2 && y >= q.top - 2 && y <= q.bottom + 4);
        if (i < 0) continue;
        this.cancelHide();
        if (this.pop?.span.id === h.span.id || this.noPop === h.span.id) return;
        this.show(h.span, i, 'pointer');
        return;
      }
    }
    this.noPop = null;
    this.hideSoon();
  }

  private show(s: Span, anchor: number, via: OpenPopover['via']): boolean {
    this.closePopover(false);
    const hit = this.hits.find((h) => h.span.id === s.id);
    if (!hit) return false;
    const rect = hit.rects[Math.min(anchor, hit.rects.length - 1)];
    const restore = via === 'keyboard' ? this.selection() : null;
    let open: OpenPopover | null = null;
    const ctx: SuggestionContext = {
      span: { ...s, alternatives: [...s.alternatives] },
      rect,
      via,
      choose: (text: string) => {
        this.sync();
        const live = this.draft.liveSpans().find((x) => x.id === s.id);
        if (live && open?.restore) {
          // Keep the caret where it was, moved by the length change.
          const d = text.length - live.text.length;
          const map = (p: number) => (p >= live.end ? p + d : p > live.start ? live.start + text.length : p);
          open.restore = [map(open.restore[0]), map(open.restore[1])];
        }
        this.draft.choose(s.id, text);
        this.write();
        this.closePopover(via === 'keyboard');
      },
      dismiss: () => {
        this.draft.dismiss(s.id);
        this.closePopover(via === 'keyboard');
        this.schedule();
      },
      close: () => this.closePopover(via === 'keyboard'),
    };
    const content = this.opts.renderSuggestions
      ? this.opts.renderSuggestions(ctx)
      : defaultPopover(ctx, this.labels, via === 'pointer' ? this.hint : '');
    if (!content) {
      this.noPop = s.id; // do not ask again while the pointer stays on the word
      return false;
    }
    const doc = this.el.ownerDocument;
    const host = doc.createElement('div');
    host.className = 'vocaret-pop-host';
    // Layout only, inline: the look belongs to the content.
    Object.assign(host.style, {
      position: 'fixed',
      inset: 'auto',
      left: '0',
      top: '0',
      margin: '0',
      padding: '0',
      border: '0',
      background: 'transparent',
      color: 'inherit',
      overflow: 'visible',
      width: 'max-content',
      height: 'auto',
      maxWidth: 'calc(100vw - 16px)',
      pointerEvents: 'auto',
      zIndex: 'var(--vocaret-pop-z, 2147483001)',
    });
    const cs = this.cs ?? getComputedStyle(this.el);
    host.dir = cs.direction === 'rtl' ? 'rtl' : 'ltr';
    host.style.setProperty('--vocaret-textarea-font', cs.fontFamily);
    if (this.scheme) host.dataset.scheme = this.scheme;
    host.append(content);
    const root = rootOf(this.el);
    (isShadow(root) ? root : root.body).appendChild(host);
    // The top layer, where the browser has it: above every stacking context.
    if (typeof host.showPopover === 'function') {
      host.popover = 'manual';
      host.showPopover();
    }
    const win = doc.defaultView ?? window;
    const onPointer = (e: Event) => {
      const path = e.composedPath();
      if (path.includes(host)) return;
      if (open?.via === 'pointer' && path.includes(this.el)) return; // clicking into the text it is about
      this.closePopover(false);
    };
    win.addEventListener('pointerdown', onPointer, true);
    open = {
      span: s,
      via,
      host,
      content,
      anchor,
      restore,
      offPointer: () => win.removeEventListener('pointerdown', onPointer, true),
    };
    host.addEventListener('mouseenter', () => this.cancelHide());
    host.addEventListener('mouseleave', () => this.hideSoon());
    host.addEventListener('keydown', (e) => this.onPopKey(e));
    host.addEventListener('focusout', (e) => {
      const to = e.relatedTarget as Node | null;
      if (to && !host.contains(to) && to !== this.el && this.pop === open) this.closePopover(false);
    });
    this.pop = open;
    this.place(open, rect);
    if (via === 'keyboard') this.focusItem(0);
    this.schedule(); // mark the word active
    return true;
  }

  private place(p: OpenPopover, word: DOMRect) {
    const doc = this.el.ownerDocument;
    const hs = p.host.style;
    hs.maxHeight = '';
    hs.overflowY = '';
    const size = p.host.getBoundingClientRect();
    const view = { width: doc.documentElement.clientWidth, height: doc.documentElement.clientHeight };
    const at = placePopover(word, size, view, { rtl: p.host.dir === 'rtl' });
    hs.left = `${at.left}px`;
    hs.top = `${at.top}px`;
    if (at.maxHeight !== undefined) {
      hs.maxHeight = `${at.maxHeight}px`;
      hs.overflowY = 'auto';
    }
    p.host.dataset.placement = at.side;
    p.content.dataset.placement = at.side;
    // The host may have switched theme while it is open.
    if (this.scheme) p.host.dataset.scheme = this.scheme;
    else delete p.host.dataset.scheme;
  }

  /** The popover's items, in order. */
  private items(): HTMLElement[] {
    const host = this.pop?.host;
    if (!host) return [];
    return Array.from(
      host.querySelectorAll<HTMLElement>('[role="menuitem"], [role="option"], button:not([disabled]), a[href], [tabindex]:not([tabindex="-1"])'),
    );
  }

  private focusItem(i: number) {
    const items = this.items();
    if (!items.length) return;
    const n = ((i % items.length) + items.length) % items.length;
    // A roving tab stop over the built-in menu's items.
    for (const it of items) if (it.getAttribute('role') === 'menuitem') it.tabIndex = it === items[n] ? 0 : -1;
    items[n].focus({ preventScroll: true });
  }

  private popHasFocus(p: OpenPopover | null = this.pop): boolean {
    const a = rootOf(this.el).activeElement;
    return !!a && !!p?.host.contains(a);
  }

  private onKey(e: KeyboardEvent) {
    if (e.isComposing || this.composing) return;
    if (e.key === 'Escape' && this.pop) {
      e.preventDefault();
      e.stopPropagation();
      this.closePopover(false);
      return;
    }
    if (this.matchShortcut?.(e) && this.openSuggestions()) {
      e.preventDefault();
      e.stopPropagation();
    }
  }

  private onPopKey(e: KeyboardEvent) {
    const p = this.pop;
    if (!p) return;
    const target = e.target as HTMLElement;
    if (e.key === 'Escape' || e.key === 'Tab') {
      e.preventDefault();
      e.stopPropagation();
      this.closePopover(true);
      return;
    }
    // Inputs in a custom popover keep their own keys.
    if (/^(INPUT|TEXTAREA|SELECT)$/.test(target.tagName) || target.isContentEditable) return;
    const items = this.items();
    const i = items.findIndex((it) => it === target || it.contains(target));
    const rtl = p.host.dir === 'rtl';
    let to: number | null = null;
    switch (e.key) {
      case 'ArrowDown':
        to = i + 1;
        break;
      case 'ArrowUp':
        to = i - 1;
        break;
      case 'ArrowRight':
        to = rtl ? i - 1 : i + 1;
        break;
      case 'ArrowLeft':
        to = rtl ? i + 1 : i - 1;
        break;
      case 'Home':
        to = 0;
        break;
      case 'End':
        to = items.length - 1;
        break;
      case 'Enter':
      case ' ':
        if (i >= 0) {
          // Activate here: the browser's own activation would land on the
          // textarea once focus has moved back to it.
          e.preventDefault();
          items[i].click();
        }
        return;
      default:
        return;
    }
    e.preventDefault();
    this.focusItem(to);
  }

  private cancelHide() {
    if (this.hideTimer) clearTimeout(this.hideTimer);
    this.hideTimer = null;
  }

  private hideSoon() {
    if (!this.pop || this.pop.via !== 'pointer' || this.hideTimer) return;
    this.hideTimer = setTimeout(() => {
      this.hideTimer = null;
      if (this.pop?.via === 'pointer') this.closePopover(false);
    }, 250);
  }

  /** Close the popover; `restoreFocus` puts focus and the caret back in the textarea. */
  private closePopover(restoreFocus: boolean) {
    const p = this.pop;
    this.cancelHide();
    if (!p) return;
    this.pop = null;
    p.offPointer();
    if (restoreFocus || this.popHasFocus(p)) {
      this.el.focus({ preventScroll: true });
      if (p.restore) this.el.setSelectionRange(p.restore[0], p.restore[1]);
    }
    const host = p.host;
    host.dataset.state = 'closing';
    host.style.pointerEvents = 'none';
    // Let an exit animation run (none under reduced motion or without the stylesheet).
    void getComputedStyle(p.content).animationName;
    const anims = typeof host.getAnimations === 'function' ? host.getAnimations({ subtree: true }) : [];
    if (!anims.length || this.destroyed) host.remove();
    else {
      this.closing.add(host);
      const done = () => {
        host.remove();
        this.closing.delete(host);
      };
      Promise.all(anims.map((a) => a.finished)).then(done, done);
      setTimeout(done, 300);
    }
    this.schedule();
  }

  /** Remove every listener, node and timer the composer added. The draft stays usable. */
  destroy(): void {
    if (this.destroyed) return;
    this.closePopover(false);
    this.destroyed = true;
    this.composing = false; // its compositionend listener goes away below
    this.cleanup.forEach((f) => f());
    this.cleanup.length = 0;
    this.observers.forEach((o) => o.disconnect());
    this.observers = [];
    cancelFrame(this.raf);
    cancelFrame(this.hoverRaf);
    this.raf = this.hoverRaf = 0;
    for (const h of this.closing) h.remove();
    this.closing.clear();
    this.layer?.remove();
    this.layer = null; // write() and schedule() are inert from here on
    this.mirror = null;
    this.mirrorText = null;
    this.marks.clear();
    this.hits = [];
  }
}

/** The built-in popover: why the word is marked, its alternatives, and keep. */
function defaultPopover(ctx: SuggestionContext, labels: SuggestionLabels, hint: string): HTMLElement {
  const { span: s } = ctx;
  const pop = document.createElement('div');
  pop.className = 'vocaret-pop';
  pop.dataset.kind = s.kind;
  const why = document.createElement('div');
  why.className = 'why';
  why.id = `vocaret-why-${++popoverIds}`;
  const reason = document.createElement('span');
  reason.textContent = labels.reason(s);
  reason.dir = 'auto';
  why.append(reason);
  if (hint) {
    const k = document.createElement('kbd');
    k.className = 'hint';
    k.textContent = hint;
    k.setAttribute('aria-hidden', 'true');
    why.append(k);
  }
  const menu = document.createElement('div');
  menu.className = 'alts';
  menu.setAttribute('role', 'menu');
  menu.setAttribute('aria-orientation', 'horizontal');
  menu.setAttribute('aria-label', labels.menu(s));
  menu.setAttribute('aria-describedby', why.id);
  const item = (label: string, onClick: () => void, cls: string) => {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = cls;
    b.textContent = label;
    b.dir = 'auto';
    b.setAttribute('role', 'menuitem');
    b.tabIndex = -1;
    b.addEventListener('mousedown', (e) => e.preventDefault()); // keep the textarea's focus and caret
    b.addEventListener('click', onClick);
    menu.append(b);
  };
  for (const alt of s.alternatives) item(alt, () => ctx.choose(alt), 'alt');
  item(labels.keep(s), () => ctx.dismiss(), 'keep');
  pop.append(why, menu);
  return pop;
}

function intersect(a: Rect, b: Rect): Rect {
  return { left: Math.max(a.left, b.left), top: Math.max(a.top, b.top), right: Math.min(a.right, b.right), bottom: Math.min(a.bottom, b.bottom) };
}

/** 'dark' when the text colour is light (the host is in a dark theme); null when it cannot tell. */
function schemeOf(color: string): 'light' | 'dark' | null {
  let m = /^rgba?\(\s*([\d.]+)[\s,]+([\d.]+)[\s,]+([\d.]+)(?:[\s,/]+([\d.]+%?))?/.exec(color);
  if (m) {
    if (m[4] !== undefined && parseFloat(m[4]) === 0) return null;
    const [r, g, b] = [m[1], m[2], m[3]].map((x) => {
      const c = parseFloat(x) / 255;
      return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
    });
    return 0.2126 * r + 0.7152 * g + 0.0722 * b > 0.4 ? 'dark' : 'light';
  }
  m = /^ok(?:lch|lab)\(\s*([\d.]+)(%?)/.exec(color);
  if (m) return parseFloat(m[1]) / (m[2] ? 100 : 1) > 0.65 ? 'dark' : 'light';
  return null;
}

const KEY_CODES: Record<string, string> = {
  '.': 'Period', ',': 'Comma', '/': 'Slash', ';': 'Semicolon', "'": 'Quote', '[': 'BracketLeft', ']': 'BracketRight',
  '-': 'Minus', '=': 'Equal', '`': 'Backquote', '\\': 'Backslash', ' ': 'Space', space: 'Space',
};

/** "Mod+." / "Ctrl+Shift+K" -> a keydown predicate. `Mod` is Cmd on macOS, Ctrl elsewhere. */
function parseShortcut(spec: string, mac: boolean): (e: KeyboardEvent) => boolean {
  const parts = spec.split('+');
  let key = parts.pop() ?? '';
  if (key === '' && spec.endsWith('+')) {
    key = '+';
    parts.pop();
  }
  const want = { ctrl: false, meta: false, alt: false, shift: false };
  for (const raw of parts) {
    const p = raw.trim().toLowerCase();
    if (p === 'mod') want[mac ? 'meta' : 'ctrl'] = true;
    else if (p === 'ctrl' || p === 'control') want.ctrl = true;
    else if (p === 'cmd' || p === 'command' || p === 'meta') want.meta = true;
    else if (p === 'alt' || p === 'option' || p === 'opt') want.alt = true;
    else if (p === 'shift') want.shift = true;
  }
  const k = key.toLowerCase();
  const code = KEY_CODES[k] ?? (/^[a-z]$/.test(k) ? `Key${k.toUpperCase()}` : /^\d$/.test(k) ? `Digit${k}` : '');
  return (e) =>
    e.ctrlKey === want.ctrl &&
    e.metaKey === want.meta &&
    e.altKey === want.alt &&
    e.shiftKey === want.shift &&
    ((e.key ?? '').toLowerCase() === k || (!!code && e.code === code));
}

function shortcutLabel(spec: string, mac: boolean): string {
  const names: Record<string, [string, string]> = {
    mod: ['⌘', 'Ctrl'], ctrl: ['⌃', 'Ctrl'], control: ['⌃', 'Ctrl'], cmd: ['⌘', 'Meta'], command: ['⌘', 'Meta'],
    meta: ['⌘', 'Meta'], alt: ['⌥', 'Alt'], option: ['⌥', 'Alt'], opt: ['⌥', 'Alt'], shift: ['⇧', 'Shift'],
  };
  const parts = spec.split('+');
  const key = parts.pop() || '+';
  const mods = parts.filter(Boolean).map((p) => names[p.trim().toLowerCase()]?.[mac ? 0 : 1] ?? p);
  const k = key.length === 1 ? key.toUpperCase() : key;
  return mac ? mods.join('') + k : [...mods, k].join('+');
}
