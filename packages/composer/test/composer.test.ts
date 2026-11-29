// @vitest-environment jsdom
import { afterEach, describe, expect, it } from 'vitest';
import { Composer, type EngineEvent } from '../src';

const final = (transcript: string): EngineEvent => ({ kind: 'final', text: transcript, transcript });
const partial = (transcript: string): EngineEvent => ({ kind: 'partial', text: transcript, transcript });
const finished: EngineEvent = { kind: 'finished' };

let composer: Composer | null = null;

function mount(value: string, caret: number, opts = {}) {
  const el = document.createElement('textarea');
  document.body.append(el);
  el.value = value;
  el.setSelectionRange(caret, caret);
  composer = new Composer(el, { suggestions: false, ...opts });
  return el;
}

afterEach(() => {
  composer?.destroy();
  composer = null;
  document.body.textContent = '';
});

describe('Composer', () => {
  it('dictates at the caret and leaves the caret after the take', () => {
    const el = mount('Hello world', 5);
    composer!.startTake();
    composer!.handle(final('there'));
    composer!.handle(finished);
    expect(el.value).toBe('Hello there world');
    expect(el.selectionStart).toBe(11);
    expect(composer!.draft.caret).toBe(11);
  });

  it('puts a second take at the caret, not at the end of the text', () => {
    const el = mount('Hello world', 5);
    composer!.startTake();
    composer!.handle(final('there'));
    composer!.handle(finished);
    // The mic is clicked again; nothing touched the textarea in between.
    composer!.startTake();
    composer!.handle(final('again'));
    composer!.handle(finished);
    expect(el.value).toBe('Hello there again world');
  });

  it('follows a caret the user moved while the field was not focused', () => {
    const el = mount('one two three', 13);
    el.setSelectionRange(3, 3); // no keyup/mouseup reaches the composer
    composer!.startTake();
    composer!.handle(final('and'));
    composer!.handle(finished);
    expect(el.value).toBe('one and two three');
  });

  it('moves the caret with the dictation until the user puts it somewhere else', () => {
    const el = mount('Intro. ', 7);
    composer!.startTake();
    composer!.handle(partial('Hello'));
    expect(el.selectionStart).toBe(12); // following the live text

    el.setSelectionRange(2, 2); // the user clicks into "Intro"
    composer!.handle(partial('Hello there'));
    expect(el.value).toBe('Intro. Hello there');
    expect([el.selectionStart, el.selectionEnd]).toEqual([2, 2]);

    // Typing there keeps the caret there too, and the dictation goes on after it.
    el.value = 'InXtro. Hello there';
    el.setSelectionRange(3, 3);
    composer!.handle(final('Hello there, friend.'));
    expect(el.value).toBe('InXtro. Hello there, friend.');
    expect([el.selectionStart, el.selectionEnd]).toEqual([3, 3]);

    // A selection survives as well.
    el.setSelectionRange(0, 6);
    composer!.handle(partial('Hello there, friend. And'));
    expect([el.selectionStart, el.selectionEnd]).toEqual([0, 6]);

    // Back at the end of the live text, the caret follows again.
    el.setSelectionRange(el.value.length, el.value.length);
    composer!.handle(final('Hello there, friend. And more.'));
    expect(el.value).toBe('InXtro. Hello there, friend. And more.');
    expect(el.selectionStart).toBe(el.value.length);
  });

  it('shifts a caret that sits after the live text as the text grows', () => {
    const el = mount('Hello world', 5);
    composer!.startTake();
    composer!.handle(partial('there'));
    expect(el.value).toBe('Hello there world');
    el.setSelectionRange(17, 17); // the user moves to the end
    composer!.handle(partial('there now'));
    expect(el.value).toBe('Hello there now world');
    expect(el.selectionStart).toBe(21);
  });

  it('tells a framework about its edits with one input event per change', () => {
    const el = mount('', 0);
    let inputs = 0;
    el.addEventListener('input', () => inputs++);
    composer!.startTake();
    composer!.handle(final('Hi.'));
    composer!.handle(finished);
    expect(el.value).toBe('Hi.');
    expect(inputs).toBe(1);
  });

  it('calls onSend for "send it" and is inert after destroy', () => {
    let sent = 0;
    const el = mount('', 0, { onSend: () => sent++ });
    composer!.startTake();
    composer!.handle({ kind: 'final', text: '', transcript: 'Ship it.', command: 10, command_said: 'Send it.' });
    expect(sent).toBe(1);
    composer!.destroy();
    composer!.destroy(); // idempotent
    el.value = 'typed later';
    el.dispatchEvent(new Event('input'));
    expect(composer!.draft.value).toBe('Ship it.');
  });
});
