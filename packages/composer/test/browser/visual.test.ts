import { afterEach, describe, expect, it } from 'vitest';
import { cdp, page, userEvent } from 'vitest/browser';
import { emulate, finalWith, frames, hoverAt, marks, mount, popHost, rectOf, shot, shotDevice, unmountAll } from './helpers';

// Review screenshots land in artifacts/ui-review/composer/. The assertions
// check what can be checked without eyes: colours per theme, forced colours,
// reduced motion.

afterEach(async () => {
  unmountAll();
  await emulate([]);
  await cdp().send('Emulation.clearDeviceMetricsOverride', {});
  await page.viewport(414, 896);
  document.documentElement.style.cssText = '';
});

const F1 = 'Move the session store from Redis to Postgres and update useSessionCache in the readies adapter.';
const LIVE = `${F1} Then run the migrations`;

const DARK_CSS = 'background:#1a1c20; color:#e4e6ea; border-color:#33363d;';

async function scene({ css = '', dark = false, live = true, value = 'Plan for the agent:' } = {}) {
  document.documentElement.style.cssText = dark ? 'background:#111316; color-scheme:dark;' : 'background:#f6f7f9;';
  const m = mount(value, { vocabulary: () => ['Redis', 'Postgres', 'useSessionCache'] }, { css: (dark ? DARK_CSS : '') + css });
  m.composer.startTake();
  m.composer.handle(finalWith(F1, { Postgres: { heard: 'post grace' }, useSessionCache: { heard: 'use session cash' }, readies: {} }));
  if (live)
    m.composer.handle({ kind: 'partial', text: LIVE, transcript: LIVE, transcript_stable_bytes: new TextEncoder().encode(`${F1} Then run `).length });
  else m.composer.handle({ kind: 'finished' });
  await frames(2);
  return m;
}

async function hoverWord(el: HTMLTextAreaElement, kind: 'uncertain' | 'corrected') {
  const w = rectOf(marks(`.parlance-ul.${kind}`)[0]);
  await hoverAt(el, w.left + w.width / 2, w.top + w.height / 2);
  await expect.poll(() => popHost()).not.toBeNull();
}

async function keyboardOpen(el: HTMLTextAreaElement, caret = el.value.length) {
  el.focus();
  el.setSelectionRange(caret, caret);
  await userEvent.keyboard('{Control>}.{/Control}');
  await frames();
}

/** Relative lightness 0..1 of any CSS colour (computed styles may serialise as oklch()). */
const lum = (color: string) => {
  const c = document.createElement('canvas').getContext('2d', { willReadFrequently: true })!;
  c.fillStyle = color;
  c.fillRect(0, 0, 1, 1);
  const [r, g, b] = c.getImageData(0, 0, 1, 1).data;
  return (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255;
};

describe('review screenshots', () => {
  it('light, 1x: underlines, live tail, hover popover', async () => {
    await page.viewport(560, 360);
    const { el } = await scene({ css: 'width:500px; height:150px;' });
    await hoverWord(el, 'uncertain');
    const pop = popHost()!.querySelector<HTMLElement>('.parlance-pop')!;
    expect(lum(getComputedStyle(pop).backgroundColor)).toBeGreaterThan(0.9);
    expect(pop.querySelector('.hint')!.textContent).toBe('Ctrl+.');
    await shot('light-1x-hover');
  });

  it('light, 1x: keyboard popover on a corrected word, focus ring', async () => {
    await page.viewport(560, 360);
    const { el } = await scene({ css: 'width:500px; height:150px;', live: false });
    await keyboardOpen(el, el.value.indexOf('useSessionCache') + 16);
    expect(document.activeElement?.matches(':focus-visible')).toBe(true);
    await shot('light-1x-keyboard-corrected');
  });

  it('dark host, 1x: follows the textarea, not the OS setting', async () => {
    await page.viewport(560, 360);
    await emulate([{ name: 'prefers-color-scheme', value: 'light' }]);
    const { el } = await scene({ css: 'width:500px; height:150px;', dark: true });
    await keyboardOpen(el, el.value.indexOf('adapter'));
    const host = popHost()!;
    expect(host.dataset.scheme).toBe('dark');
    expect(lum(getComputedStyle(host.querySelector('.parlance-pop')!).backgroundColor)).toBeLessThan(0.25);
    await shot('dark-1x-keyboard');
  });

  it('light host on a dark OS stays light', async () => {
    await emulate([{ name: 'prefers-color-scheme', value: 'dark' }]);
    const { el } = await scene({ live: false });
    await keyboardOpen(el);
    expect(lum(getComputedStyle(popHost()!.querySelector('.parlance-pop')!).backgroundColor)).toBeGreaterThan(0.9);
  });

  it('2x, light and dark', async () => {
    await page.viewport(560, 360);
    await cdp().send('Emulation.setDeviceMetricsOverride', { width: 0, height: 0, deviceScaleFactor: 2, mobile: false });
    expect(devicePixelRatio).toBe(2);
    let m = await scene({ css: 'width:500px; height:150px;' });
    await hoverWord(m.el, 'uncertain');
    await shotDevice('light-2x-hover');
    unmountAll();
    m = await scene({ css: 'width:500px; height:150px;', dark: true });
    await keyboardOpen(m.el, m.el.value.indexOf('adapter'));
    await shotDevice('dark-2x-keyboard');
  });

  it('narrow textarea: wrapped words and tail; the popover stays on screen', async () => {
    await page.viewport(320, 420);
    const { el } = await scene({ css: 'left:12px; width:296px; height:190px; top:210px;' });
    await keyboardOpen(el, el.value.indexOf('adapter'));
    const pop = rectOf(popHost()!);
    expect(pop.left).toBeGreaterThanOrEqual(8);
    expect(pop.right).toBeLessThanOrEqual(320 - 8 + 0.5);
    expect(pop.top).toBeGreaterThanOrEqual(8);
    expect(pop.bottom).toBeLessThanOrEqual(420 - 8 + 0.5);
    await shot('narrow-wrapped');
  });

  it('wide textarea', async () => {
    await page.viewport(1100, 260);
    const { el } = await scene({ css: 'width:1040px; height:110px;' });
    await hoverWord(el, 'corrected');
    await shot('wide-hover');
  });

  it('scrolled textarea: clipped to the text area', async () => {
    await page.viewport(560, 300);
    const lines = Array.from({ length: 6 }, (_, i) => `Earlier line ${i + 1}.`).join('\n');
    const { el } = await scene({ css: 'width:500px; height:110px;', value: lines + '\n', live: false });
    el.scrollTop = el.scrollHeight - el.clientHeight - 14; // a line cut in half at the bottom edge
    await frames(2);
    const layer = document.querySelector<HTMLElement>('.parlance-layer')!;
    expect(layer.style.clipPath).toMatch(/^inset\(/);
    await shot('scrolled-clipped');
  });

  it('RTL', async () => {
    await page.viewport(560, 300);
    document.documentElement.style.cssText = 'background:#f6f7f9;';
    const m = mount('', { vocabulary: () => ['Redis'] }, { css: 'width:500px; direction:rtl;' });
    m.composer.startTake();
    m.composer.handle(finalWith('انقل الجلسات إلى readies ثم حدّث الملف القديم.', { readies: {}, 'القديم': {} }));
    m.composer.handle({ kind: 'finished' });
    await frames(2);
    await keyboardOpen(m.el);
    const host = popHost()!;
    expect(host.dir).toBe('rtl');
    const word = rectOf(marks('.parlance-ul.active')[0]);
    expect(Math.abs(rectOf(host).right - word.right)).toBeLessThan(1.5); // aligned with the word's start (its right edge)
    await shot('rtl-keyboard');
  });

  it('forced colours: system colours, dotted and solid underlines, no shadow', async () => {
    await page.viewport(560, 360);
    await emulate([{ name: 'forced-colors', value: 'active' }]);
    const { el } = await scene({ css: 'width:500px; height:150px;' });
    await keyboardOpen(el, el.value.indexOf('adapter'));
    expect(getComputedStyle(marks('.parlance-ul.uncertain')[0]).borderBottomStyle).toBe('dotted');
    expect(getComputedStyle(marks('.parlance-ul.corrected')[0]).borderBottomStyle).toBe('solid');
    expect(getComputedStyle(marks('.parlance-live')[0]).borderBottomStyle).toBe('dashed');
    expect(getComputedStyle(popHost()!.querySelector('.parlance-pop')!).boxShadow).toBe('none');
    await shot('forced-colors');
  });

  it('reduced motion: no animation on open, close or new underlines', async () => {
    await emulate([{ name: 'prefers-reduced-motion', value: 'reduce' }]);
    const { el } = await scene({ live: false });
    await keyboardOpen(el);
    const host = popHost()!;
    expect(host.getAnimations({ subtree: true })).toHaveLength(0);
    expect(document.querySelector('.parlance-layer')!.getAnimations({ subtree: true })).toHaveLength(0);
    await userEvent.keyboard('{Escape}');
    expect(document.querySelector('.parlance-pop-host')).toBeNull(); // removed at once
  });

  it('with motion: the popover animates in and out', async () => {
    await emulate([{ name: 'prefers-reduced-motion', value: 'no-preference' }]);
    const { el } = await scene({ live: false });
    await keyboardOpen(el);
    await userEvent.keyboard('{Escape}');
    const closing = document.querySelector<HTMLElement>('.parlance-pop-host[data-state="closing"]');
    expect(closing).not.toBeNull();
    await expect.poll(() => document.querySelector('.parlance-pop-host')).toBeNull();
  });
});
