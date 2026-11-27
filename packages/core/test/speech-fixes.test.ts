import { describe, expect, it } from 'vitest';
import { compileVocab, createDictation, processUtterance, wordsFromMarkup, type Action, type BatchEngine, type ComposerAdapter, type Word } from '../src';

const vocab = compileVocab(['Redis', 'Postgres', 'kubectl', '/compact', 'composer.tsx']);
const run = (markup: string, opts: Parameters<typeof processUtterance>[1] = {}) =>
  processUtterance(wordsFromMarkup(markup), { vocabulary: vocab, ...opts });
const textOf = (actions: Action[]) => actions.filter((a) => a.type === 'insert').map((a: any) => a.text).join(' | ');

describe('self-correction as Parakeet punctuates it', () => {
  it('repairs across a full stop before the cue', () => {
    expect(textOf(run('Meet on Tuesday. No, wait, on Wednesday.').actions)).toBe('Meet on Wednesday.');
    expect(textOf(run("Let's move sessions to Redis. No, wait, actually Postgres.").actions)).toBe("Let's move sessions to Postgres.");
  });
  it('allows the cue itself to be split by full stops', () => {
    expect(textOf(run('Meet on Tuesday. No. Wait. On Wednesday.').actions)).toBe('Meet on Wednesday.');
  });
  it('does not treat an answer to a question as a repair', () => {
    expect(textOf(run('Is it ready? No wait, not yet.').actions)).toBe('Is it ready? No wait, not yet.');
    expect(textOf(run('Did it pass? No, no, it failed.').actions)).toBe('Did it pass? No, no, it failed.');
  });
  it('still handles the inline forms', () => {
    expect(textOf(run("Let's move sessions to readies~0.79, no wait, actually Postgres.").actions)).toBe("Let's move sessions to Postgres.");
    expect(textOf(run('Set the timeout to 30 seconds, sorry, 60 seconds.').actions)).toBe('Set the timeout to 60 seconds.');
  });
});

describe('vocabulary with accents', () => {
  it('merges confident split words that sound exactly like a term', () => {
    expect(textOf(run('Move the data to post grace today.').actions)).toBe('Move the data to Postgres today.');
  });
  it('leaves ordinary prose alone', () => {
    expect(textOf(run('The light was red is what I said.').actions)).toBe('The light was red is what I said.');
    expect(textOf(run('We post updates daily.').actions)).toBe('We post updates daily.');
  });
});

describe('spoken symbols', () => {
  const t = (s: string) => textOf(run(s).actions);
  it('builds paths', () => {
    expect(t('Open source slash components slash app dot tsx.')).toBe('Open source/components/app.tsx.');
    expect(t('cd dot dot slash lib.')).toBe('cd ../lib.');
    expect(t('Edit the dot env file.')).toBe('Edit the .env file.');
  });
  it('builds flags', () => {
    expect(t('Run npm test dash dash watch.')).toBe('Run npm test --watch.');
    expect(t('Run git commit dash m.')).toBe('Run git commit -m.');
    expect(t('Try ls minus la.')).toBe('Try ls -la.');
    expect(t('Run npm test dash, dash, watch.')).toBe('Run npm test --watch.');
  });
  it('builds slash commands and hyphenated names', () => {
    expect(t('Type slash review please.')).toBe('Type /review please.');
    expect(t('Check the payments dash service logs.')).toBe('Check the payments-service logs.');
    expect(t('Use snake underscore case.')).toBe('Use snake_case.');
  });
  it('keeps vocabulary spellings and prose', () => {
    expect(t('Run slash compact.')).toBe('Run /compact.');
    expect(t('Type slash /review now.')).toBe('Type /review now.');
    expect(t('Fix composer dot tsx.')).toBe('Fix composer.tsx.');
    expect(t('Add a dash of salt.')).toBe('Add a dash of salt.');
    expect(t('Five minus two is three.')).toBe('Five minus two is three.');
    expect(t('Use a slash.')).toBe('Use a slash.');
  });
  it('can be turned off', () => {
    expect(textOf(run('Run npm test dash dash watch.', { symbols: false }).actions)).toBe('Run npm test dash dash watch.');
  });
});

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
  return { adapter, get text() { return text; }, moveCaret: (p: number) => (sel = { start: p, end: p }) };
}

describe('session', () => {
  const noEngine: BatchEngine = { kind: 'batch', id: 'none', transcribe: async () => ({ words: [] }) };
  const setup = (initial = '') => {
    const c = memoryComposer(initial);
    const d = createDictation({ engine: noEngine, adapter: c.adapter, vocabulary: ['Postgres', 'Redis'] });
    return { c, d };
  };

  it('corrects the previous utterance when a pause split off "no wait"', () => {
    const { c, d } = setup('Plan:');
    d.feedText("let's move sessions to Redis.");
    d.feedText('No wait, actually Postgres.');
    expect(c.text).toBe("Plan: Let's move sessions to Postgres.");
    d.feedText('Scratch that.');
    expect(c.text).toBe("Plan: Let's move sessions to Redis.");
  });

  it('does not reach back once the caret moved', () => {
    const { c, d } = setup('');
    d.feedText('Meet on Tuesday.');
    c.moveCaret(0);
    d.feedText('No wait, on Wednesday.');
    expect(c.text).not.toContain('Meet on Wednesday');
  });

  it('drops short utterances the engine was unsure about', async () => {
    const words: Word[] = [{ text: 'Hmm,', confidence: 0.3 }, { text: 'the', confidence: 0.35 }];
    const engine: BatchEngine = { kind: 'batch', id: 'x', transcribe: async () => ({ words }) };
    const c = memoryComposer('');
    const d = createDictation({ engine, adapter: c.adapter });
    await d.feedAudio(new Float32Array(16000));
    expect(c.text).toBe('');
  });
});
