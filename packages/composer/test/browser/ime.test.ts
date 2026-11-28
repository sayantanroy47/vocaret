import { afterEach, describe, expect, it } from 'vitest';
import { cdp } from 'vitest/browser';
import { frames, marks, mount, unmountAll } from './helpers';

afterEach(unmountAll);

const partial = (transcript: string) => ({ kind: 'partial', text: transcript, transcript });
const final = (transcript: string) => ({ kind: 'final', text: transcript, transcript });

/** What a browser does while an IME composes `text` at the caret, step by step. */
function compose(el: HTMLTextAreaElement) {
  let at = el.selectionStart;
  let len = 0;
  return {
    start() {
      at = el.selectionStart;
      el.dispatchEvent(new CompositionEvent('compositionstart', { data: '' }));
    },
    update(text: string) {
      el.setRangeText(text, at, at + len, 'end');
      len = text.length;
      el.dispatchEvent(new CompositionEvent('compositionupdate', { data: text }));
      el.dispatchEvent(new InputEvent('input', { inputType: 'insertCompositionText', data: text, isComposing: true, bubbles: true }));
    },
    end(text: string) {
      this.update(text);
      el.dispatchEvent(new CompositionEvent('compositionend', { data: text }));
    },
  };
}

describe('IME composition', () => {
  it('does not write to the textarea while the user composes, then merges both', async () => {
    const { el, composer } = mount('Note: ');
    el.focus();
    composer.startTake();
    composer.handle(partial('Hello'));
    expect(el.value).toBe('Note: Hello');
    el.setSelectionRange(0, 0); // composing at the start, away from dictation
    const ime = compose(el);
    ime.start();
    ime.update('に');
    const writes: string[] = [];
    el.addEventListener('input', () => writes.push(el.value));
    composer.handle(partial('Hello world'));
    composer.handle(final('Hello world.'));
    // The composition is intact: dictation did not touch the textarea.
    expect(el.value).toBe('にNote: Hello');
    ime.update('にほ');
    ime.end('日本');
    expect(el.value).toBe('日本Note: Hello world.');
    expect(composer.draft.value).toBe(el.value);
    composer.handle(final('Hello world. More.'));
    expect(el.value).toBe('日本Note: Hello world. More.');
    composer.handle({ kind: 'finished' });
    expect(writes.length).toBeGreaterThan(0);
  });

  it('composing at the live caret: the user text follows dictation, then dictation continues after it', async () => {
    const { el, composer } = mount('');
    el.focus();
    composer.startTake();
    composer.handle(partial('Hello wor'));
    expect(el.selectionStart).toBe(9);
    const ime = compose(el);
    ime.start();
    ime.update('に');
    composer.handle(partial('Hello world'));
    expect(el.value).toBe('Hello worに');
    ime.end('日本');
    expect(el.value).toBe('Hello world日本');
    composer.handle(partial('Hello world again'));
    expect(el.value).toBe('Hello world日本 again');
    composer.handle(final('Hello world again.'));
    expect(el.value).toBe('Hello world日本 again.');
    expect(el.value.match(/日本/g)).toHaveLength(1);
  });

  it('a cancelled composition leaves just dictation', async () => {
    const { el, composer } = mount('');
    el.focus();
    composer.startTake();
    const ime = compose(el);
    ime.start();
    ime.update('に');
    composer.handle(partial('Hi'));
    ime.end(''); // Escape in the IME
    expect(el.value).toBe('Hi');
  });

  it('hides the underlines while composing and brings them back after', async () => {
    const { el, composer } = mount('');
    composer.startTake();
    composer.handle({
      kind: 'final',
      text: 'Check readies.',
      transcript: 'Check readies.',
      words: [
        { text: 'Check', confidence: 0.9, flags: 0 },
        { text: 'readies.', confidence: 0.3, flags: 2 },
      ],
    });
    composer.handle({ kind: 'finished' });
    await frames();
    const layer = document.querySelector<HTMLElement>('.parlance-layer')!;
    expect(marks()).toHaveLength(1);
    el.focus();
    el.setSelectionRange(0, 0);
    const ime = compose(el);
    ime.start();
    ime.update('に');
    await frames();
    expect(layer.style.visibility).toBe('hidden');
    ime.end('日');
    await frames();
    expect(layer.style.visibility).toBe('');
    expect(el.value).toBe('日Check readies.');
    expect(composer.draft.liveSpans().map((s) => [s.start, s.text])).toEqual([[7, 'readies']]);
  });

  it('works with a real IME composition (Chrome DevTools Protocol)', async () => {
    const { el, composer } = mount('');
    el.focus();
    composer.startTake();
    composer.handle(partial('Hello'));
    const s = cdp();
    await s.send('Input.imeSetComposition', { text: 'に', selectionStart: 1, selectionEnd: 1 });
    composer.handle(partial('Hello world'));
    expect(el.value).toBe('Helloに');
    await s.send('Input.imeSetComposition', { text: 'にほ', selectionStart: 2, selectionEnd: 2 });
    await s.send('Input.insertText', { text: '日本' });
    await frames();
    expect(el.value).toBe('Hello world日本');
    composer.handle(final('Hello world.'));
    composer.handle({ kind: 'finished' });
    expect(el.value).toBe('Hello world.日本');
    expect(composer.draft.value).toBe(el.value);
  });
});
