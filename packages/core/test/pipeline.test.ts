import { describe, expect, it } from 'vitest';
import { compileVocab, processUtterance, wordsFromMarkup, phoneticKey, findSpoken, fitInsertion, listify, alignHypotheses } from '../src';
import type { Action } from '../src';

const vocab = compileVocab([
  'Redis',
  'Postgres',
  'kubectl',
  { term: 'useState.ts', kind: 'file' },
  { term: 'useState', kind: 'symbol' },
  { term: '@reviewer', kind: 'mention' },
  { term: '/compact', kind: 'command' },
  { term: 'payments-svc', spoken: ['payments service'] },
]);

const run = (markup: string, opts: Parameters<typeof processUtterance>[1] = {}) =>
  processUtterance(wordsFromMarkup(markup), { vocabulary: vocab, ...opts });
const textOf = (actions: Action[]) => actions.filter((a) => a.type === 'insert').map((a: any) => a.text).join(' | ');

describe('markup', () => {
  it('parses confidence and alternatives before trailing punctuation', () => {
    expect(wordsFromMarkup('to readies~0.3[reedys|red is], no postgres~0.4.')).toEqual([
      { text: 'to', confidence: 1, alternatives: undefined },
      { text: 'readies,', confidence: 0.3, alternatives: ['reedys', 'red is'] },
      { text: 'no', confidence: 1, alternatives: undefined },
      { text: 'postgres.', confidence: 0.4, alternatives: undefined },
    ]);
  });
});

describe('phonetic key', () => {
  it('collapses common ASR confusions', () => {
    expect(phoneticKey('readies')).toBe(phoneticKey('Redis'));
    expect(phoneticKey('post grass'.replace(' ', ''))).toBe(phoneticKey('postgres'));
  });
});

describe('vocabulary biasing', () => {
  it('rewrites low-confidence misrecognitions to vocab terms', () => {
    const p = run('move the session store to readies~0.32 today.');
    expect(textOf(p.actions)).toBe('move the session store to Redis today.');
    const ins = p.actions[0] as any;
    expect(ins.spans[0]).toMatchObject({ kind: 'vocab', alternatives: ['readies'] });
  });

  it('leaves confident ordinary words alone', () => {
    expect(textOf(run('the radius of the circle.').actions)).toBe('the radius of the circle.');
    expect(textOf(run('I use state machines a lot.').actions)).toBe('I use state machines a lot.');
  });

  it('joins split identifiers when the engine hesitated', () => {
    expect(textOf(run('update the used~0.6 state hook.').actions)).toBe('update the useState hook.');
  });

  it('handles explicit spoken symbols', () => {
    expect(textOf(run('open use state dot ts please.').actions)).toBe('open useState.ts please.');
    expect(textOf(run('ask at reviewer to look.').actions)).toBe('ask @reviewer to look.');
    expect(textOf(run('run slash compact now.').actions)).toBe('run /compact now.');
  });

  it('needs the sigil for mentions', () => {
    expect(textOf(run('ask the reviewer agent.').actions)).toBe('ask the reviewer agent.');
  });

  it('uses hand-written spoken forms', () => {
    expect(textOf(run('restart the payments service.').actions)).toBe('restart the payments-svc.');
  });

  it('trusts the prior more as acoustic confidence drops', () => {
    expect(textOf(run('check Qabecl~0.07 rollout.').actions)).toBe('check kubectl rollout.');
    expect(textOf(run('check Qabecl rollout.').actions)).toBe('check Qabecl rollout.');
  });
});

describe('cleanup', () => {
  it('drops fillers and fixes casing', () => {
    expect(textOf(run('Um, so we should, uh, ship it.').actions)).toBe('So we should ship it.');
    expect(textOf(run('It failed on, um, CI, and, uh, locally.').actions)).toBe('It failed on CI, and locally.');
  });
  it('collapses stutters', () => {
    expect(textOf(run('I I think the the build is in the in the cache.').actions)).toBe('I think the build is in the cache.');
  });
  it('applies strong self-repairs', () => {
    expect(textOf(run("Let's move it to readies~0.3, no wait, actually postgres, and ship.").actions)).toBe("Let's move it to Postgres, and ship.");
    expect(textOf(run('Send it to John, no I mean Sarah.').actions)).toBe('Send it to Sarah.');
    expect(textOf(run('Set the timeout to 30 seconds, sorry I mean 60 seconds.').actions)).toBe('Set the timeout to 60 seconds.');
    expect(textOf(run('Meet on Tuesday, no wait, on Wednesday at noon.').actions)).toBe('Meet on Wednesday at noon.');
  });
  it('applies weak self-repairs only with parallel structure', () => {
    expect(textOf(run('Use Redis, actually Postgres for sessions.').actions)).toBe('Use Postgres for sessions.');
    expect(textOf(run('It works, actually, pretty well.').actions)).toBe('It works, actually, pretty well.');
    expect(textOf(run('I actually think it is fine.').actions)).toBe('I actually think it is fine.');
  });
  it('keeps the original as an alternative on repaired words', () => {
    const ins = run('Send it to John, no I mean Sarah.').actions[0] as any;
    expect(ins.spans).toContainEqual(expect.objectContaining({ kind: 'repair', alternatives: ['John'] }));
  });
});

describe('commands', () => {
  const types = (m: string) => run(m).actions.map((a) => a.type);
  it('recognises whole-sentence commands only', () => {
    expect(types('Scratch that.')).toEqual(['undo-last']);
    expect(types('New line.')).toEqual(['newline']);
    expect(types('Make that a numbered list.')).toEqual(['listify']);
    expect(types('Send it.')).toEqual(['submit']);
    expect(types('We should send it after review.')).toEqual(['insert']);
  });
  it('mixes dictation and commands in order', () => {
    const p = run('Fix the flaky test. New paragraph. Then deploy. Send it.');
    expect(p.actions.map((a) => a.type)).toEqual(['insert', 'newline', 'insert', 'submit']);
  });
  it('drops the previous sentence for in-utterance scratch that', () => {
    const p = run('Use Redis. Scratch that. Use Postgres.');
    expect(textOf(p.actions)).toBe('Use Postgres.');
  });
  it('parses replace / delete with targets', () => {
    const [a] = run('Replace use state with use reducer.').actions as any[];
    expect(a).toMatchObject({ type: 'replace', target: ['use', 'state'], replacement: ['use', 'reducer'] });
    const [d] = run('Delete the word quickly.').actions as any[];
    expect(d).toMatchObject({ type: 'delete', target: ['quickly'] });
  });
  it('supports literal escape', () => {
    expect(textOf(run('Literally scratch that.').actions)).toBe('scratch that.');
  });
  it('honours a wake word', () => {
    const p = run('Send it.', { commands: { prefix: 'parlance' } });
    expect(p.actions.map((a) => a.type)).toEqual(['insert']);
    const q = run('Parlance, send it.', { commands: { prefix: 'parlance' } });
    expect(q.actions.map((a) => a.type)).toEqual(['submit']);
  });
});

describe('confidence spans', () => {
  it('underlines low-confidence words with alternatives', () => {
    const ins = run('ship the flag~0.4[flake|fleg] today.').actions[0] as any;
    expect(ins.spans).toEqual([expect.objectContaining({ kind: 'uncertain', alternatives: ['flake', 'fleg'] })]);
    expect(ins.text.slice(ins.spans[0].start, ins.spans[0].end)).toBe('flag');
  });
});

describe('grounding', () => {
  it('finds identifiers from spoken words, nearest before caret', () => {
    const doc = 'Call useState here. Later call useState again.';
    const hit = findSpoken(doc, ['use', 'state'], doc.length)!;
    expect(doc.slice(hit.start, hit.end)).toBe('useState');
    expect(hit.start).toBe(doc.lastIndexOf('useState'));
    const partial = findSpoken('the paymentsService client', ['service'], 99)!;
    expect('the paymentsService client'.slice(partial.start, partial.end)).toBe('Service');
  });
});

describe('insertion fitting', () => {
  it('joins mid-sentence', () => {
    expect(fitInsertion('We test first', 7, 7, 'Then deploy.').text).toBe(' then deploy');
    expect(fitInsertion('We testfirst', 7, 7, 'then').text).toBe(' then ');
    expect(fitInsertion('Done.', 5, 5, 'next step.').text).toBe(' Next step.');
    expect(fitInsertion('', 0, 0, 'hello there.').text).toBe('Hello there.');
    expect(fitInsertion('Ask ', 4, 4, 'Sarah about it.').text).toBe('Sarah about it.');
  });
});

describe('listify', () => {
  it('splits comma lists and sentences', () => {
    expect(listify('milk, eggs, and bread.', false)).toBe('- Milk\n- Eggs\n- Bread');
    expect(listify('Steps: build it. Test it. Ship it.', true)).toBe('Steps:\n1. Build it\n2. Test it\n3. Ship it');
  });
});

describe('n-best alignment', () => {
  it('turns phrase alternatives into word alternatives', () => {
    const w = alignHypotheses([
      { text: 'deploy to staging now', confidence: 0.9 },
      { text: 'deploy to staining now', confidence: 0.1 },
    ]);
    expect(w[2]).toMatchObject({ text: 'staging', alternatives: ['staining'] });
    expect(w[2].confidence).toBeLessThan(0.6);
    expect(w[0].confidence).toBe(0.9);
  });
});
