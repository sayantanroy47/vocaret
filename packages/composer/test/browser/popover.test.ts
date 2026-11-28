import { afterEach, describe, expect, it } from 'vitest';
import { page, userEvent } from 'vitest/browser';
import { dictate, finalWith, frames, hoverAt, marks, mount, popHost, rectOf, unmountAll } from './helpers';

afterEach(async () => {
  unmountAll();
  await page.viewport(414, 896);
});

const TEXT = 'Move sessions to Postgres and check readies today.';
const vocab = () => ['Redis', 'Postgres'];

/** Mount, dictate TEXT with `readies` uncertain and `Postgres` rewritten, and wait for the underlines. */
async function setup(css = '', opts = {}) {
  const m = mount('', { vocabulary: vocab, ...opts }, { css });
  dictate(m.composer, finalWith(TEXT, { readies: {}, Postgres: { heard: 'post grace' } }));
  await frames();
  return m;
}

const wordMark = (cls: 'uncertain' | 'corrected') => marks(`.parlance-ul.${cls}`)[0];
/** Visible text, without the bidi isolates around the word. */
const plain = (t: string | null | undefined) => (t ?? '').replace(/[⁦-⁩]/g, '');
const active = () => document.activeElement as HTMLElement | null;
const items = () => Array.from(popHost()?.querySelectorAll<HTMLElement>('[role="menuitem"]') ?? []);

async function openByKeyboard(el: HTMLTextAreaElement, caret: number) {
  el.focus();
  el.setSelectionRange(caret, caret);
  await userEvent.keyboard('{Control>}.{/Control}');
  await frames();
}

describe('hover', () => {
  it('opens under the word and closes when the pointer leaves', async () => {
    const { el } = await setup();
    const w = rectOf(wordMark('uncertain'));
    await hoverAt(el, w.left + w.width / 2, w.top + w.height / 2);
    await expect.poll(() => popHost()).not.toBeNull();
    await frames();
    const pop = rectOf(popHost()!);
    expect(pop.top).toBeGreaterThanOrEqual(w.bottom);
    expect(pop.top - w.bottom).toBeLessThan(12);
    // Lined up with the word's start, unless that would cross the viewport edge.
    const want = Math.min(w.left, document.documentElement.clientWidth - 8 - pop.width);
    expect(Math.abs(pop.left - want)).toBeLessThan(1.5);
    expect(wordMark('uncertain').classList.contains('active')).toBe(true);
    expect(items().map((b) => plain(b.textContent))).toEqual(['Redis', 'Keep “readies”']);
    // Hovering does not take focus from wherever it is.
    expect(active()).not.toBe(items()[0]);
    // Onto the textarea away from the word: the popover goes after a short grace period.
    await hoverAt(el, el.getBoundingClientRect().left + 4, el.getBoundingClientRect().top + 4); // padding, never under the popover
    await expect.poll(() => popHost(), { timeout: 2000 }).toBeNull();
    // Back on the word, then off the textarea entirely.
    await hoverAt(el, w.left + 4, w.top + w.height / 2);
    await expect.poll(() => popHost()).not.toBeNull();
    const out = document.createElement('div');
    out.style.cssText = 'position:absolute; left:0; top:600px; width:200px; height:40px;';
    document.body.append(out);
    await userEvent.hover(out);
    await expect.poll(() => popHost(), { timeout: 2000 }).toBeNull();
  });

  it('choosing an alternative with the mouse replaces the word and keeps the caret', async () => {
    const { el } = await setup();
    el.focus();
    el.setSelectionRange(4, 4);
    const w = rectOf(wordMark('uncertain'));
    await hoverAt(el, w.left + 4, w.top + w.height / 2);
    await expect.poll(() => popHost()).not.toBeNull();
    await userEvent.click(items()[0]);
    expect(el.value).toBe(TEXT.replace('readies', 'Redis'));
    expect(active()).toBe(el);
    expect(el.selectionStart).toBe(4);
    await expect.poll(() => popHost()).toBeNull();
  });
});

describe('placement', () => {
  it('flips above the word when there is no room below', async () => {
    await page.viewport(414, 400);
    await setup('top:330px; height:60px;');
    const { el } = { el: document.querySelector('textarea')! };
    await openByKeyboard(el, TEXT.indexOf('readies') + 3);
    const w = rectOf(wordMark('uncertain'));
    const pop = rectOf(popHost()!);
    expect(popHost()!.dataset.placement).toBe('above');
    expect(pop.bottom).toBeLessThanOrEqual(w.top);
    expect(pop.top).toBeGreaterThanOrEqual(8);
  });

  it('is clamped into the viewport', async () => {
    await page.viewport(360, 500);
    const { el } = await setup('left:150px; width:200px;');
    await openByKeyboard(el, TEXT.length);
    const pop = rectOf(popHost()!);
    expect(pop.right).toBeLessThanOrEqual(360 - 8 + 0.5);
    expect(pop.left).toBeGreaterThanOrEqual(8);
  });

  it('follows the word when the page scrolls, and closes when the word leaves the view', async () => {
    await page.viewport(414, 600);
    document.body.style.height = '2400px';
    const { el } = await setup('top:200px;');
    await openByKeyboard(el, TEXT.indexOf('readies'));
    const gap = rectOf(popHost()!).top - rectOf(wordMark('uncertain')).bottom;
    window.scrollTo(0, 80);
    await frames(3);
    expect(rectOf(popHost()!).top - rectOf(wordMark('uncertain')).bottom).toBeCloseTo(gap, 0);
    window.scrollTo(0, 600); // the textarea is above the viewport now
    await frames(3);
    expect(popHost()).toBeNull();
    expect(active()).toBe(el); // focus came back from the popover
    document.body.style.height = '';
  });

  it('closes when the textarea scrolls the word out of view', async () => {
    const lines = Array.from({ length: 10 }, (_, i) => `Line ${i + 1}.`).join('\n');
    const m = mount(lines + '\n', { vocabulary: vocab });
    dictate(m.composer, finalWith('Check readies.', { readies: {} }));
    m.el.scrollTop = m.el.scrollHeight;
    await frames();
    await openByKeyboard(m.el, m.el.value.length);
    expect(popHost()).not.toBeNull();
    m.el.scrollTop = 0;
    await frames(3);
    expect(popHost()).toBeNull();
  });

  it('brings a word scrolled out of view into view when opened from the keyboard', async () => {
    const lines = Array.from({ length: 10 }, (_, i) => `Line ${i + 1}.`).join('\n');
    const m = mount('', { vocabulary: vocab });
    dictate(m.composer, finalWith('Check readies.', { readies: {} }));
    m.el.value += '\n' + lines;
    m.el.dispatchEvent(new Event('input'));
    m.el.scrollTop = m.el.scrollHeight;
    await frames();
    expect(marks()).toHaveLength(0);
    await openByKeyboard(m.el, 'Check readies.'.length);
    expect(popHost()).not.toBeNull();
    expect(marks()).toHaveLength(1);
  });
});

describe('keyboard', () => {
  it('Ctrl+. opens the word at or before the caret as a menu with focus in it; arrows move; Enter chooses', async () => {
    const { el } = await setup();
    const caret = TEXT.indexOf('today'); // after "readies", before "today"
    await openByKeyboard(el, caret);
    const host = popHost()!;
    const menu = host.querySelector('[role="menu"]')!;
    expect(plain(menu.getAttribute('aria-label'))).toBe('Suggestions for “readies”');
    const desc = document.getElementById(menu.getAttribute('aria-describedby')!)!;
    expect(desc.textContent).toContain('Not sure (40%)');
    const [redis, keep] = items();
    expect(active()).toBe(redis);
    expect(redis.tabIndex).toBe(0);
    expect(keep.tabIndex).toBe(-1);
    await userEvent.keyboard('{ArrowRight}');
    expect(active()).toBe(keep);
    await userEvent.keyboard('{ArrowRight}'); // wraps
    expect(active()).toBe(redis);
    await userEvent.keyboard('{ArrowLeft}');
    expect(active()).toBe(keep);
    await userEvent.keyboard('{Home}');
    expect(active()).toBe(redis);
    await userEvent.keyboard('{Enter}');
    expect(el.value).toBe(TEXT.replace('readies', 'Redis')); // no newline leaked into the textarea
    expect(active()).toBe(el);
    const moved = caret + 'Redis'.length - 'readies'.length;
    expect([el.selectionStart, el.selectionEnd]).toEqual([moved, moved]);
    await expect.poll(() => popHost()).toBeNull();
    // The chosen word is now a correction; Ctrl+. offers going back.
    await openByKeyboard(el, moved);
    expect(items().map((b) => plain(b.textContent))).toEqual(['readies', 'Keep “Redis”']);
  });

  it('Space activates too, and "keep" removes the underline', async () => {
    const { el } = await setup();
    await openByKeyboard(el, TEXT.indexOf('readies') + 2); // inside the word
    await userEvent.keyboard('{End}');
    await userEvent.keyboard(' ');
    expect(el.value).toBe(TEXT);
    expect(marks('.parlance-ul.uncertain')).toHaveLength(0);
    expect(active()).toBe(el);
    expect(el.selectionStart).toBe(TEXT.indexOf('readies') + 2);
  });

  it('Escape closes and puts focus and the caret back', async () => {
    const { el } = await setup();
    el.focus();
    el.setSelectionRange(30, 33);
    await userEvent.keyboard('{Control>}.{/Control}');
    await frames();
    expect(popHost()!.textContent).toContain('Postgres'); // nearest before the caret
    await userEvent.keyboard('{ArrowDown}');
    await userEvent.keyboard('{Escape}');
    expect(popHost()).toBeNull();
    expect(active()).toBe(el);
    expect([el.selectionStart, el.selectionEnd]).toEqual([30, 33]);
    expect(el.value).toBe(TEXT);
  });

  it('Tab closes and returns to the textarea', async () => {
    const { el } = await setup();
    await openByKeyboard(el, TEXT.length);
    await userEvent.keyboard('{Tab}');
    expect(popHost()).toBeNull();
    expect(active()).toBe(el);
  });

  it('a click outside closes it', async () => {
    const { el } = await setup();
    const out = document.createElement('button');
    out.textContent = 'elsewhere';
    out.style.cssText = 'position:absolute; left:24px; top:400px;';
    document.body.append(out);
    await openByKeyboard(el, TEXT.length);
    expect(popHost()).not.toBeNull();
    await userEvent.click(out);
    expect(popHost()).toBeNull();
  });

  it('does nothing (and leaves the key alone) without an underlined word before the caret', async () => {
    const { el } = await setup();
    let prevented: boolean | null = null;
    el.addEventListener('keydown', (e) => (prevented = e.defaultPrevented));
    await openByKeyboard(el, 3);
    expect(popHost()).toBeNull();
    expect(prevented).toBe(false);
  });

  it('Escape in the textarea closes a hover popover and is consumed', async () => {
    const { el } = await setup();
    el.focus();
    const w = rectOf(wordMark('uncertain'));
    await hoverAt(el, w.left + 4, w.top + 4);
    await expect.poll(() => popHost()).not.toBeNull();
    let prevented = false;
    // A host listener on the textarea itself still runs and can check defaultPrevented.
    el.addEventListener('keydown', (e) => (prevented = e.defaultPrevented), { once: true });
    await userEvent.keyboard('{Escape}');
    expect(popHost()).toBeNull();
    expect(prevented).toBe(true);
  });

  it('takes a custom shortcut, or none', async () => {
    const { el } = await setup('', { shortcut: 'Alt+Enter' });
    await openByKeyboard(el, TEXT.length);
    expect(popHost()).toBeNull();
    await userEvent.keyboard('{Alt>}{Enter}{/Alt}');
    await frames();
    expect(popHost()).not.toBeNull();
    unmountAll();
    const m2 = await setup('', { shortcut: false });
    await openByKeyboard(m2.el, TEXT.length);
    expect(popHost()).toBeNull();
    expect(m2.composer.openSuggestions()).toBe(true); // the method still works
  });

  it('labels can be replaced', async () => {
    const { el } = await setup('', {
      labels: { keep: (s: { text: string }) => `Behalten: ${s.text}`, reason: () => 'Unsicher', menu: () => 'Vorschläge' },
    });
    await openByKeyboard(el, TEXT.length);
    expect(items().map((b) => plain(b.textContent))).toEqual(['Redis', 'Behalten: readies']);
    expect(popHost()!.querySelector('[role="menu"]')!.getAttribute('aria-label')).toBe('Vorschläge');
  });
});

describe('renderSuggestions', () => {
  it('a custom popover gets the same placement, keyboard focus and dismissal', async () => {
    await page.viewport(414, 400);
    const seen: string[] = [];
    const { el } = await setup('top:330px; height:60px;', {
      renderSuggestions: (ctx: any) => {
        seen.push(ctx.via);
        const box = document.createElement('div');
        box.className = 'my-menu';
        box.style.cssText = 'background:#eee; padding:4px; width:150px; height:60px';
        for (const alt of ctx.span.alternatives) {
          const b = document.createElement('button');
          b.textContent = alt;
          b.onclick = () => ctx.choose(alt);
          box.append(b);
        }
        const keep = document.createElement('button');
        keep.textContent = 'ok';
        keep.onclick = ctx.dismiss;
        box.append(keep);
        return box;
      },
    });
    await openByKeyboard(el, TEXT.length);
    const box = document.querySelector<HTMLElement>('.my-menu')!;
    expect(seen).toEqual(['keyboard']);
    expect(box.dataset.placement).toBe('above');
    expect(rectOf(box).bottom).toBeLessThanOrEqual(rectOf(wordMark('uncertain')).top);
    expect(active()?.textContent).toBe('Redis');
    await userEvent.keyboard('{ArrowRight}');
    expect(active()?.textContent).toBe('ok');
    await userEvent.keyboard('{Escape}');
    expect(document.querySelector('.my-menu')).toBeNull();
    expect(active()).toBe(el);
    // Returning null: no popover, and no error.
    unmountAll();
    const m = mount('', { renderSuggestions: () => null });
    dictate(m.composer, finalWith(TEXT, { readies: {} }));
    await frames();
    expect(m.composer.openSuggestions()).toBe(false);
  });
});
