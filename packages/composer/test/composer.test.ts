// @vitest-environment jsdom
import { afterEach, describe, expect, it } from 'vitest';
import { Composer, type EngineEvent } from '../src';

const final = (transcript: string): EngineEvent => ({ kind: 'final', text: transcript, transcript });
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
