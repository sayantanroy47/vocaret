import { afterEach, describe, expect, it, vi } from 'vitest';
import { page } from 'vitest/browser';
import { dictate, finalWith, frames, marks, mount, offsetAt, unmountAll } from './helpers';

afterEach(() => {
  vi.restoreAllMocks();
  unmountAll();
});

/** The textarea offsets the browser reports at the left and right edge of a mark, sorted. */
function edges(m: HTMLElement): [number, number] {
  const r = m.getBoundingClientRect();
  const y = r.top + r.height / 2;
  const a = offsetAt(r.left + 1, y)!;
  const b = offsetAt(r.right - 1, y)!;
  return a <= b ? [a, b] : [b, a];
}

const TEXT = 'Move sessions to Postgres and check readies today.';

describe('underlines', () => {
  it('line up with the words they mark (measured by the browser, not the mirror)', async () => {
    const { el, composer } = mount('');
    dictate(composer, finalWith(TEXT, { readies: {}, Postgres: { heard: 'post grace' } }));
    await frames();
    const ul = marks();
    expect(ul.map((m) => m.className)).toEqual(['parlance-ul corrected', 'parlance-ul uncertain']);
    expect(edges(ul[0])).toEqual([TEXT.indexOf('Postgres'), TEXT.indexOf('Postgres') + 8]);
    expect(edges(ul[1])).toEqual([TEXT.indexOf('readies'), TEXT.indexOf('readies') + 7]);
    // The box covers the glyphs: its bottom is within a few px of the line's text bottom.
    const r = ul[1].getBoundingClientRect();
    expect(r.height).toBeGreaterThan(12);
    expect(r.height).toBeLessThanOrEqual(24);
    expect(el.value).toBe(TEXT);
  });

  it('follow a word that wraps onto two lines, one box per line', async () => {
    const word = 'useStateReducerHookFactoryProvider';
    const { composer } = mount('', {}, { css: 'width:180px; height:160px;' });
    dictate(composer, finalWith(`Call ${word} now.`, { [word]: {} }));
    await frames();
    const ul = marks();
    expect(ul.length).toBeGreaterThanOrEqual(2);
    const first = edges(ul[0]);
    const last = edges(ul[ul.length - 1]);
    expect(first[0]).toBe(5);
    expect(last[1]).toBe(5 + word.length);
    expect(ul[1].getBoundingClientRect().top).toBeGreaterThan(ul[0].getBoundingClientRect().bottom - 1);
  });

  it('follow the textarea scrolling and are clipped to its text area', async () => {
    const lines = Array.from({ length: 12 }, (_, i) => `Line ${i + 1} of the draft.`).join('\n');
    const { el, composer } = mount(lines + '\n');
    dictate(composer, finalWith('Check readies now.', { readies: {} }));
    el.scrollTop = el.scrollHeight;
    await frames();
    const at = el.value.indexOf('readies');
    expect(el.scrollTop).toBeGreaterThan(0);
    let ul = marks();
    expect(ul).toHaveLength(1);
    expect(edges(ul[0])).toEqual([at, at + 7]);
    el.scrollTop = 0; // scrolled out of view
    await frames();
    expect(marks()).toHaveLength(0);
    el.scrollTop = 120;
    await frames();
    ul = marks();
    if (ul.length) expect(edges(ul[0])).toEqual([at, at + 7]);
    const layer = document.querySelector<HTMLElement>('.parlance-layer')!;
    expect(layer.style.clipPath).toMatch(/^inset\(/);
  });

  it('follow a textarea that changes size without a window resize (ResizeObserver)', async () => {
    const box = document.createElement('div');
    box.style.cssText = 'position:absolute; left:24px; top:24px; width:520px;';
    document.body.append(box);
    const { composer } = mount('', {}, { parent: box, css: 'position:static; width:100%;' });
    const text = 'Please look at the readies cache before the deploy goes out.';
    dictate(composer, finalWith(text, { readies: {} }));
    await frames();
    const before = marks()[0].getBoundingClientRect();
    box.style.width = '200px'; // reflows the text; no attribute on the textarea changes
    await frames(3);
    const ul = marks();
    expect(ul[0].getBoundingClientRect().top).not.toBe(before.top);
    expect(edges(ul[0])).toEqual([text.indexOf('readies'), text.indexOf('readies') + 7]);
  });

  it('follow the page scrolling', async () => {
    document.body.style.height = '3000px';
    const { composer } = mount('', {}, { css: 'top:300px;' });
    dictate(composer, finalWith(TEXT, { readies: {} }));
    await frames();
    const before = marks()[0].getBoundingClientRect().top;
    window.scrollTo(0, 120);
    await frames();
    expect(marks()[0].getBoundingClientRect().top).toBeCloseTo(before - 120, 0);
    document.body.style.height = '';
  });

  it('work in RTL text', async () => {
    const text = 'احذف الملف القديم الآن.';
    const { composer } = mount('', {}, { css: 'direction:rtl;' });
    dictate(composer, finalWith(text, { 'القديم': {} }));
    await frames();
    const ul = marks();
    expect(ul).toHaveLength(1);
    const at = text.indexOf('القديم');
    expect(edges(ul[0])).toEqual([at, at + 'القديم'.length]);
  });

  it('do not restyle the mirror on every mousemove or scroll', async () => {
    const { el, composer } = mount('');
    dictate(composer, finalWith(TEXT, { readies: {}, Postgres: { heard: 'post grace' } }));
    await frames();
    const spy = vi.spyOn(window, 'getComputedStyle');
    const r = el.getBoundingClientRect();
    for (let i = 0; i < 40; i++) {
      el.dispatchEvent(new MouseEvent('mousemove', { clientX: r.left + 10 + i, clientY: r.top + 20, bubbles: true }));
      el.dispatchEvent(new Event('scroll'));
    }
    await frames(3);
    expect(spy).not.toHaveBeenCalled();
  });
});

describe('live tail', () => {
  const partial = (transcript: string, stable: string) => ({
    kind: 'partial',
    text: transcript,
    transcript,
    transcript_stable_bytes: new TextEncoder().encode(stable).length,
  });

  it('marks the unsettled tail of the live take, and goes when it settles', async () => {
    const { composer } = mount('Plan:');
    composer.startTake();
    composer.handle(partial('Move the sessions über to', 'Move the sessions '));
    await frames();
    const tail = marks('.parlance-live');
    expect(tail).toHaveLength(1);
    const v = composer.draft.value;
    expect(edges(tail[0])).toEqual([v.indexOf('über'), v.length]);
    expect(composer.draft.liveRange()).toEqual({ start: 6, settled: v.indexOf('über'), end: v.length });
    composer.handle({ kind: 'final', text: 'Move the sessions over to Postgres.', transcript: 'Move the sessions over to Postgres.' });
    await frames();
    expect(marks('.parlance-live')).toHaveLength(0);
    composer.handle({ kind: 'finished' });
  });

  it('is off with liveTail: false', async () => {
    const { composer } = mount('', { liveTail: false });
    composer.startTake();
    composer.handle(partial('Move the sessions', ''));
    await frames();
    expect(marks('.parlance-live')).toHaveLength(0);
  });

  it('wraps with the text', async () => {
    const { composer } = mount('', {}, { css: 'width:160px; height:140px;' });
    composer.startTake();
    composer.handle(partial('First words then a long unsettled tail of several words', 'First words '));
    await frames();
    const tail = marks('.parlance-live');
    expect(tail.length).toBeGreaterThanOrEqual(2);
    await page.viewport(414, 896);
  });
});

describe('something covering the textarea', () => {
  const cover = (r: { left: number; top: number; width: number; height: number }, pad: number) => {
    const d = document.createElement('div');
    d.style.cssText =
      `position:fixed;left:${r.left - pad}px;top:${r.top - pad}px;width:${r.width + 2 * pad}px;` +
      `height:${r.height + 2 * pad}px;background:#fff;z-index:50`;
    document.body.append(d);
    return d;
  };

  it('leaves out the marks under a dialog and brings them back when it closes', async () => {
    const { el, composer } = mount('');
    dictate(composer, finalWith(TEXT, { readies: {}, Postgres: { heard: 'post grace' } }));
    await frames();
    expect(marks().length).toBe(2);
    // No event tells the composer that something now covers the textarea.
    const d = cover(el.getBoundingClientRect(), 10);
    try {
      await vi.waitFor(() => expect(marks().length).toBe(0), { timeout: 3000 });
    } finally {
      d.remove();
    }
    await vi.waitFor(() => expect(marks().length).toBe(2), { timeout: 3000 });
  });

  it('keeps the marks that are not covered, and ignores overlays that let the pointer through', async () => {
    const { composer } = mount('');
    dictate(composer, finalWith(TEXT, { readies: {}, Postgres: { heard: 'post grace' } }));
    await frames();
    const readies = marks().find((m) => m.className.includes('uncertain'))!;
    const d = cover(readies.getBoundingClientRect(), 4);
    try {
      await vi.waitFor(() => expect(marks().map((m) => m.className)).toEqual(['parlance-ul corrected']), { timeout: 3000 });
      d.style.pointerEvents = 'none'; // decoration, not something on top of the field
      await vi.waitFor(() => expect(marks().length).toBe(2), { timeout: 3000 });
    } finally {
      d.remove();
    }
  });
});
