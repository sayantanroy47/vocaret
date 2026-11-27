import { describe, expect, it, vi } from 'vitest';
import { createDictation, type ComposerAdapter, type BatchEngine } from '../src';

function memoryComposer(initial = '') {
  let text = initial;
  let sel = { start: text.length, end: text.length };
  const subs = new Set<() => void>();
  const adapter: ComposerAdapter = {
    getText: () => text,
    getSelection: () => sel,
    setSelection: (start, end) => (sel = { start, end }),
    replace(start, end, t) {
      text = text.slice(0, start) + t + text.slice(end);
      sel = { start: start + t.length, end: start + t.length };
      subs.forEach((s) => s());
    },
    subscribe(cb) {
      subs.add(cb);
      return () => subs.delete(cb);
    },
  };
  const userType = (t: string) => {
    text = text.slice(0, sel.start) + t + text.slice(sel.end);
    sel = { start: sel.start + t.length, end: sel.start + t.length };
    subs.forEach((s) => s());
  };
  return { adapter, get text() { return text; }, userType, moveCaret: (p: number) => (sel = { start: p, end: p }) };
}

const noEngine: BatchEngine = { kind: 'batch', id: 'none', transcribe: async () => ({ words: [] }) };

describe('Dictation session', () => {
  const setup = (initial = '', extra: Partial<Parameters<typeof createDictation>[0]> = {}) => {
    const c = memoryComposer(initial);
    const d = createDictation({ engine: noEngine, adapter: c.adapter, vocabulary: ['Postgres', 'Redis', { term: 'useState', kind: 'symbol' }], ...extra });
    return { c, d };
  };

  it('inserts with smart spacing and keeps undo history', () => {
    const { c, d } = setup('Plan:');
    d.feedText('move sessions to Postgres.');
    expect(c.text).toBe('Plan: Move sessions to Postgres.');
    d.feedText('Then drop the old tables.');
    expect(c.text).toBe('Plan: Move sessions to Postgres. Then drop the old tables.');
    d.feedText('Scratch that.');
    expect(c.text).toBe('Plan: Move sessions to Postgres.');
  });

  it('grounds replace commands against the draft and transfers identifier style', () => {
    const { c, d } = setup('Wrap it in useState and call useState again.');
    d.feedText('Replace use state with use reducer.');
    expect(c.text).toBe('Wrap it in useState and call useReducer again.');
    d.feedText('Scratch that.');
    expect(c.text).toBe('Wrap it in useState and call useState again.');
  });

  it('never splits a word at the caret and lowercases mid-sentence', () => {
    const { c, d } = setup('The build is flaky on CI.');
    c.moveCaret(c.text.indexOf('flaky') + 2);
    d.feedText("Let's say.");
    expect(c.text).toBe("The build is flaky let's say on CI.");
  });

  it('falls back to dictation when the replace target is absent', () => {
    const { c, d } = setup('');
    d.feedText('Replace the cache with Redis.');
    expect(c.text).toBe('Replace the cache with Redis.');
  });

  it('tracks spans through user edits and swaps alternatives', () => {
    const { c, d } = setup('');
    d.feedText('ship the flag~0.4[flake] today.');
    expect(c.text).toBe('Ship the flag today.');
    const span = d.getState().spans[0];
    expect(c.text.slice(span.start, span.end)).toBe('flag');
    c.moveCaret(0);
    c.userType('Please ');
    const moved = d.getState().spans[0];
    expect(c.text.slice(moved.start, moved.end)).toBe('flag');
    d.chooseAlternative(moved.id, 'flake');
    expect(c.text).toBe('Please Ship the flake today.');
    // the old word is now an alternative of the new one
    expect(d.getState().spans[0].alternatives).toContain('flag');
  });

  it('drops a span once the user types into it', () => {
    const { c, d } = setup('');
    d.feedText('ship the flag~0.4 today.');
    const s = d.getState().spans[0];
    c.moveCaret(s.end);
    c.userType('s');
    expect(d.getState().spans).toHaveLength(0);
  });

  it('turns the last dictation into a list', () => {
    const { c, d } = setup('Groceries:');
    d.feedText('milk, eggs and bread.');
    d.feedText('Make that a list.');
    expect(c.text).toBe('Groceries:\n- Milk\n- Eggs\n- Bread');
  });

  it('submits after a cancellable delay', async () => {
    vi.useFakeTimers();
    const onSubmit = vi.fn();
    const { d } = setup('Ready', { onSubmit, submitDelayMs: 1000 });
    d.feedText('Send it.');
    expect(d.getState().pendingSubmit).toBe(true);
    d.feedText('Cancel.');
    vi.advanceTimersByTime(1500);
    expect(onSubmit).not.toHaveBeenCalled();
    d.feedText('Send it.');
    vi.advanceTimersByTime(1100);
    expect(onSubmit).toHaveBeenCalledTimes(1);
    vi.useRealTimers();
  });

  it('runs batch engines through the queue', async () => {
    const engine: BatchEngine = {
      kind: 'batch',
      id: 'fake',
      transcribe: async (_a, req) => {
        expect(req.hints).toContain('Postgres');
        expect(req.context).toBe('Note:');
        return { words: [{ text: 'use', confidence: 0.9 }, { text: 'post', confidence: 0.4 }, { text: 'grass.', confidence: 0.4 }] };
      },
    };
    const c = memoryComposer('Note:');
    const d = createDictation({ engine, adapter: c.adapter, vocabulary: ['Postgres'] });
    await d.feedAudio(new Float32Array(16000));
    expect(c.text).toBe('Note: Use Postgres.');
  });
});
