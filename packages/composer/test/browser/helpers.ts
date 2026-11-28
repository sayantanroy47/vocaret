/// <reference types="@vitest/browser-playwright" />
import { cdp, commands, page, userEvent } from 'vitest/browser';
import { Composer, WORD_UNCERTAIN, type ComposerOptions, type EngineEvent, type EngineWord } from '../../src';

/** Where review screenshots go (relative to this folder): artifacts/ui-review/composer/. */
export const SHOTS = '../../../../artifacts/ui-review/composer';

export const TEXTAREA_CSS =
  'position:absolute; left:24px; top:24px; width:360px; height:120px; box-sizing:border-box; margin:0;' +
  'padding:10px 12px; border:1px solid #c9ccd1; border-radius:8px; font:16px/24px Arial, sans-serif; color:#1d1f23; background:#fff; resize:none;';

export interface Mounted {
  el: HTMLTextAreaElement;
  composer: Composer;
}

const mounted: Mounted[] = [];

export function mount(
  value = '',
  opts: ComposerOptions = {},
  { css = '', parent = document.body as Node, caret = value.length }: { css?: string; parent?: Node; caret?: number } = {},
): Mounted {
  const el = document.createElement('textarea');
  el.style.cssText = TEXTAREA_CSS + css;
  el.value = value;
  (parent as ParentNode).append(el);
  el.setSelectionRange(caret, caret);
  const composer = new Composer(el, opts);
  const m = { el, composer };
  mounted.push(m);
  return m;
}

export function unmountAll() {
  for (const { el, composer } of mounted.splice(0)) {
    composer.destroy();
    el.remove();
  }
  document.body.textContent = '';
  window.scrollTo(0, 0);
}

export const frames = (n = 2) =>
  new Promise<void>((resolve) => {
    const step = (k: number) => (k <= 0 ? resolve() : requestAnimationFrame(() => step(k - 1)));
    step(n);
  });

export const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

/** A FINAL whose listed words are marked uncertain (or rewritten, with `heard`). */
export function finalWith(transcript: string, marks: Record<string, { heard?: string; confidence?: number }> = {}): EngineEvent {
  const words: EngineWord[] = transcript.split(/\s+/).map((t) => {
    const core = t.replace(/[.,;:!?]+$/, '');
    const m = marks[core];
    if (!m) return { text: t, confidence: 0.95, flags: 0 };
    return m.heard
      ? { text: t, confidence: m.confidence ?? 0.9, flags: 0, original: m.heard }
      : { text: t, confidence: m.confidence ?? 0.4, flags: WORD_UNCERTAIN };
  });
  return { kind: 'final', text: transcript, transcript, words };
}

/** Dictate a whole take into the composer. */
export function dictate(composer: Composer, ...events: EngineEvent[]) {
  composer.startTake();
  for (const e of events) composer.handle(e);
  composer.handle({ kind: 'finished' });
}

/** The caret offset the browser itself reports for a point inside the textarea. */
export function offsetAt(x: number, y: number): number | null {
  const cp = (document as any).caretPositionFromPoint(x, y) as { offsetNode: Node; offset: number } | null;
  return cp && cp.offsetNode?.nodeName === 'TEXTAREA' ? cp.offset : null;
}

export const marks = (sel = '.parlance-ul', root: ParentNode = document) => Array.from(root.querySelectorAll<HTMLElement>(sel));

export const popHost = (root: ParentNode = document) => root.querySelector<HTMLElement>('.parlance-pop-host:not([data-state="closing"])');

/** Move the real pointer to a viewport point over `el`. */
export async function hoverAt(el: HTMLElement, x: number, y: number) {
  const r = el.getBoundingClientRect();
  await userEvent.hover(el, { position: { x: x - r.left - el.clientLeft, y: y - r.top - el.clientTop }, force: true } as any);
}

export async function emulate(features: { name: string; value: string }[]) {
  await cdp().send('Emulation.setEmulatedMedia', { features });
}

export async function shot(name: string, element?: Element) {
  await frames(3);
  await sleep(260); // let enter animations finish
  return page.screenshot({ path: `${SHOTS}/${name}.png`, scale: 'device', ...(element ? { element } : {}) });
}

/**
 * A screenshot at the device pixel ratio (Vitest's own is taken at 1x): the
 * test frame's area of the top page, through the DevTools protocol.
 */
export async function shotDevice(name: string) {
  await frames(3);
  await sleep(260);
  const frame = window.frameElement?.getBoundingClientRect();
  const clip = frame
    ? { x: frame.left, y: frame.top, width: frame.width, height: frame.height, scale: 1 }
    : { x: 0, y: 0, width: innerWidth, height: innerHeight, scale: 1 };
  const { data } = (await cdp().send('Page.captureScreenshot', { format: 'png', clip })) as { data: string };
  // writeFile resolves from the package root, not this folder.
  await commands.writeFile(`../../artifacts/ui-review/composer/${name}.png`, data, 'base64');
}

export function rectOf(e: Element) {
  const r = e.getBoundingClientRect();
  return { left: r.left, top: r.top, right: r.right, bottom: r.bottom, width: r.width, height: r.height };
}
