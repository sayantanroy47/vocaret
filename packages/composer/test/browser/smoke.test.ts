import { describe, expect, it } from 'vitest';
import { Composer } from '../../src';

describe('Composer in a real browser', () => {
  it('dictates at the caret of a real textarea', () => {
    const el = document.createElement('textarea');
    document.body.append(el);
    el.value = 'Hello world';
    el.setSelectionRange(5, 5);
    const composer = new Composer(el);
    composer.startTake();
    composer.handle({ kind: 'final', text: 'there', transcript: 'there' });
    composer.handle({ kind: 'finished' });
    expect(el.value).toBe('Hello there world');
    expect(el.selectionStart).toBe(11);
    composer.destroy();
    el.remove();
  });
});
