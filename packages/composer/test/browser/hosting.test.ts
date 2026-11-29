import { afterEach, describe, expect, it, vi } from 'vitest';
import { userEvent } from 'vitest/browser';
import { Command, Composer, type Effect } from '../../src';
import { dictate, finalWith, frames, hoverAt, marks, mount, popHost, rectOf, TEXTAREA_CSS, unmountAll } from './helpers';

afterEach(() => {
  vi.restoreAllMocks();
  unmountAll();
});

const TEXT = 'Move sessions to Postgres and check readies today.';

describe('shadow DOM', () => {
  function shadowTextarea() {
    const hostEl = document.createElement('div');
    document.body.append(hostEl);
    const root = hostEl.attachShadow({ mode: 'open' });
    const el = document.createElement('textarea');
    el.style.cssText = TEXTAREA_CSS;
    root.append(el);
    return { root, el };
  }

  it('puts the layer and the stylesheet in the shadow root, and sees focus there', async () => {
    const { root, el } = shadowTextarea();
    const composer = new Composer(el, { vocabulary: () => ['Redis'] });
    try {
      dictate(composer, finalWith(TEXT, { readies: {} }));
      await frames();
      expect(document.querySelector('.vocaret-layer')).toBeNull();
      const ul = marks('.vocaret-ul', root);
      expect(ul).toHaveLength(1);
      expect(root.querySelector('style[data-vocaret="composer"]')).not.toBeNull();
      // The stylesheet reached the shadow root: the underline is drawn.
      expect(getComputedStyle(ul[0]).backgroundImage).toContain('gradient');

      // Focus inside the shadow root: the shortcut works and the caret survives a choice.
      const caret = TEXT.indexOf('today');
      el.focus();
      el.setSelectionRange(caret, caret);
      expect(document.activeElement).not.toBe(el);
      await userEvent.keyboard('{Control>}.{/Control}');
      await frames();
      const pop = popHost(root);
      expect(pop).not.toBeNull();
      expect(root.activeElement?.getAttribute('role')).toBe('menuitem');
      await userEvent.keyboard('{Enter}');
      expect(el.value).toBe(TEXT.replace('readies', 'Redis'));
      expect(root.activeElement).toBe(el);
      expect(el.selectionStart).toBe(caret - 2); // "Redis" is two shorter than "readies"
    } finally {
      composer.destroy();
    }
  });

  it('keeps the caret after a mouse choice when focused in a shadow root', async () => {
    const { root, el } = shadowTextarea();
    const composer = new Composer(el, { vocabulary: () => ['Redis'] });
    try {
      dictate(composer, finalWith(TEXT, { readies: {} }));
      await frames();
      el.focus();
      el.setSelectionRange(3, 3);
      const w = rectOf(marks('.vocaret-ul', root)[0]);
      await hoverAt(el, w.left + 4, w.top + w.height / 2);
      await expect.poll(() => popHost(root)).not.toBeNull();
      await userEvent.click(popHost(root)!.querySelector('button')!);
      expect(el.value).toBe(TEXT.replace('readies', 'Redis'));
      expect(el.selectionStart).toBe(3);
    } finally {
      composer.destroy();
    }
  });
});

describe('two composers on one page', () => {
  it('are independent and share one stylesheet', async () => {
    const a = mount('', { vocabulary: () => ['Redis'] });
    const b = mount('', { vocabulary: () => ['Postgres'] }, { css: 'top:200px;' });
    dictate(a.composer, finalWith('Check readies.', { readies: {} }));
    dictate(b.composer, finalWith('Use post grace.', { grace: {} }));
    await frames();
    expect(document.querySelectorAll('style[data-vocaret="composer"]')).toHaveLength(1);
    expect(document.querySelectorAll('.vocaret-layer')).toHaveLength(2);
    b.el.focus();
    b.el.setSelectionRange(b.el.value.length, b.el.value.length);
    await userEvent.keyboard('{Control>}.{/Control}');
    await frames();
    expect(popHost()!.textContent).toContain('grace');
    await userEvent.keyboard('{Escape}');
    expect(document.activeElement).toBe(b.el);
    a.composer.destroy();
    await frames();
    expect(document.querySelectorAll('.vocaret-layer')).toHaveLength(1);
    expect(marks()).toHaveLength(1);
    expect(b.composer.openSuggestions()).toBe(true);
  });
});

describe('destroy', () => {
  it('leaves no listeners, observers, nodes or timers behind', async () => {
    const live = new Map<string, EventTarget>();
    const key = (t: EventTarget, type: string, fn: unknown, capture: unknown) => {
      const c = typeof capture === 'object' && capture ? !!(capture as AddEventListenerOptions).capture : !!capture;
      return JSON.stringify([ids.get(t) ?? ids.set(t, ids.size).get(t), type, fns.get(fn) ?? fns.set(fn, fns.size).get(fn), c]);
    };
    const ids = new Map<EventTarget, number>();
    const fns = new Map<unknown, number>();
    const add = EventTarget.prototype.addEventListener;
    const remove = EventTarget.prototype.removeEventListener;
    vi.spyOn(EventTarget.prototype, 'addEventListener').mockImplementation(function (this: EventTarget, type, fn, opts) {
      live.set(key(this, type, fn, opts), this);
      return add.call(this, type, fn, opts);
    });
    vi.spyOn(EventTarget.prototype, 'removeEventListener').mockImplementation(function (this: EventTarget, type, fn, opts) {
      live.delete(key(this, type, fn, opts));
      return remove.call(this, type, fn, opts);
    });
    let observing = 0;
    const RO = window.ResizeObserver;
    vi.spyOn(window, 'ResizeObserver').mockImplementation(function (cb: ResizeObserverCallback) {
      const ro = new RO(cb);
      const observe = ro.observe.bind(ro);
      const disconnect = ro.disconnect.bind(ro);
      ro.observe = (t, o) => (observing++, observe(t, o));
      ro.disconnect = () => (observing--, disconnect());
      return ro;
    } as any);

    const nodesBefore = document.body.querySelectorAll('*').length;
    const { el, composer } = mount('', { vocabulary: () => ['Redis'] });
    dictate(composer, finalWith(TEXT, { readies: {} }));
    await frames();
    // Use everything once: hover, keyboard popover, close.
    const w = rectOf(marks()[0]);
    await hoverAt(el, w.left + 4, w.top + 4);
    await expect.poll(() => popHost()).not.toBeNull();
    el.focus();
    el.setSelectionRange(el.value.length, el.value.length);
    await userEvent.keyboard('{Control>}.{/Control}');
    await frames();
    expect(popHost()).not.toBeNull();
    expect(observing).toBe(1);

    composer.destroy();
    await frames(2);
    // Every listener still reachable (on the window, the document, the
    // textarea, any connected node) is removed; ones on removed nodes go with them.
    const leftover = [...live].filter(([, t]) => !(t instanceof Node) || t.isConnected).map(([k]) => k);
    expect(leftover).toEqual([]);
    expect(observing).toBe(0);
    expect(document.querySelector('.vocaret-layer')).toBeNull();
    expect(document.querySelector('.vocaret-pop-host')).toBeNull();
    expect(document.body.querySelectorAll('*').length).toBe(nodesBefore + 1); // just the textarea
    // Inert afterwards; the draft still works.
    el.value = 'typed later';
    el.dispatchEvent(new Event('input'));
    expect(composer.draft.value).toBe(TEXT);
    composer.destroy();
  });
});

describe('a textarea that is moved or removed', () => {
  it('clips its underlines to a container it was moved into', async () => {
    const { el, composer } = mount('');
    dictate(composer, finalWith(TEXT, { readies: {} }));
    await frames();
    expect(marks()).toHaveLength(1);

    // A box that shows only the top border and padding of the textarea: none of its text.
    const box = document.createElement('div');
    box.style.cssText = 'position:absolute; left:0; top:0; width:420px; height:30px; overflow:hidden;';
    document.body.append(box);
    box.append(el);
    await expect.poll(() => marks().length).toBe(0);

    document.body.append(el);
    await expect.poll(() => marks().length).toBe(1);
  });

  it('keeps its underlines when it is moved into a shadow root', async () => {
    const { el, composer } = mount('');
    dictate(composer, finalWith(TEXT, { readies: {} }));
    await frames();
    expect(marks()).toHaveLength(1);

    const hostEl = document.createElement('div');
    document.body.append(hostEl);
    const root = hostEl.attachShadow({ mode: 'open' });
    root.append(el);
    await expect.poll(() => marks('.vocaret-ul', root).length).toBe(1);
    expect(document.querySelector('.vocaret-layer')).toBeNull();
  });

  it('closes its popover when it leaves the document', async () => {
    const { el, composer } = mount('', { vocabulary: () => ['Redis'] });
    dictate(composer, finalWith(TEXT, { readies: {} }));
    await frames();
    el.focus();
    el.setSelectionRange(el.value.length, el.value.length);
    expect(composer.openSuggestions()).toBe(true);
    await frames();
    expect(popHost()).not.toBeNull();

    el.remove(); // without destroy()
    composer.refresh();
    await expect.poll(() => popHost()).toBeNull();
    await expect.poll(() => marks().filter((m) => m.checkVisibility({ visibilityProperty: true })).length).toBe(0);
  });
});

describe('commands option', () => {
  it('dictates a command the host turned off instead of applying it', async () => {
    const onSend = vi.fn();
    const effects: Effect[] = [];
    const { el, composer } = mount('Ship the fix.', { commands: [Command.NewLine], onSend, onEffect: (e) => effects.push(e) });
    composer.startTake();
    composer.handle({ kind: 'final', text: '', transcript: '', command: Command.NewLine, command_said: 'New line.' });
    composer.handle({ kind: 'final', text: '', transcript: '', command: Command.Send, command_said: 'Send it.' });
    composer.handle({ kind: 'finished' });
    expect(el.value).toBe('Ship the fix.\nSend it.');
    expect(onSend).not.toHaveBeenCalled();
    expect(effects.map((e) => [e.command?.label, e.command?.applied, !!e.command?.disabled])).toEqual([
      ['New line', true, false],
      ['Send is turned off', false, true],
    ]);
    composer.draft.commands = true;
    composer.startTake();
    composer.handle({ kind: 'final', text: '', transcript: '', command: Command.Send, command_said: 'Send it.' });
    expect(onSend).toHaveBeenCalledTimes(1);
  });
});

describe('injectStyles: false', () => {
  it('keeps layout and placement with no built-in look', async () => {
    // A fresh document root would already have the sheet from other tests; use a shadow root.
    const hostEl = document.createElement('div');
    document.body.append(hostEl);
    const root = hostEl.attachShadow({ mode: 'open' });
    const el = document.createElement('textarea');
    el.style.cssText = TEXTAREA_CSS;
    root.append(el);
    const composer = new Composer(el, { injectStyles: false, vocabulary: () => ['Redis'] });
    try {
      dictate(composer, finalWith(TEXT, { readies: {} }));
      await frames();
      expect(root.querySelector('style')).toBeNull();
      const ul = marks('.vocaret-ul', root)[0];
      const cs = getComputedStyle(ul);
      expect(cs.position).toBe('absolute');
      expect(cs.backgroundImage).toBe('none');
      expect(ul.getBoundingClientRect().width).toBeGreaterThan(20);
      el.focus();
      el.setSelectionRange(el.value.length, el.value.length);
      await userEvent.keyboard('{Control>}.{/Control}');
      await frames();
      const host = popHost(root)!;
      expect(getComputedStyle(host).position).toBe('fixed');
      expect(rectOf(host).top).toBeGreaterThanOrEqual(rectOf(ul).bottom);
      const pop = host.querySelector<HTMLElement>('.vocaret-pop')!;
      expect(getComputedStyle(pop).boxShadow).toBe('none');
      expect(getComputedStyle(pop).backgroundColor).toBe('rgba(0, 0, 0, 0)');
      expect(getComputedStyle(host).borderTopStyle).toBe('none'); // no UA popover border either
    } finally {
      composer.destroy();
    }
  });
});
