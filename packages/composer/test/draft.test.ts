import { describe, expect, it } from 'vitest';
import { Command, Draft, findSpoken, listify, suggestTerms, WORD_REMOVED, WORD_UNCERTAIN, type EngineEvent } from '../src';

const partial = (transcript: string): EngineEvent => ({ kind: 'partial', text: transcript, transcript });
const final = (transcript: string, extra: Partial<EngineEvent> = {}): EngineEvent => ({
  kind: 'final',
  text: extra.text ?? transcript.split(/(?<=[.!?])\s+/).pop(),
  transcript,
  ...extra,
});
const cmd = (transcript: string, command: number, extra: Partial<EngineEvent> = {}): EngineEvent =>
  final(transcript, { text: '', command, ...extra });

function take(initial = '', vocab: string[] = []) {
  const d = new Draft(initial, { vocabulary: () => vocab });
  d.startTake();
  return d;
}

describe('takes', () => {
  it('renders the running transcript at the caret with sensible spacing', () => {
    const d = take('Plan:');
    d.handle(partial('Move sessions'));
    expect(d.value).toBe('Plan: Move sessions');
    d.handle(final('Move sessions to Postgres.'));
    expect(d.value).toBe('Plan: Move sessions to Postgres.');
    d.handle({ kind: 'finished' });
    expect(d.takeActive).toBe(false);
  });

  it('applies a correction that replaced the previous utterance', () => {
    const d = take();
    d.handle(final('Meet on Tuesday.'));
    d.handle(final('Meet on Wednesday.', { join: 4, text: 'Meet on Wednesday.' }));
    expect(d.value).toBe('Meet on Wednesday.');
  });

  it('dictates in the middle of text', () => {
    const d = new Draft('Hello world');
    d.caret = 5;
    d.startTake();
    d.handle(final('there'));
    expect(d.value).toBe('Hello there world');
  });
});

describe('voice commands', () => {
  it('replaces a spoken phrase, keeping the identifier style', () => {
    const d = take('Wrap it in useState and call useState again.');
    const fx = d.handle(
      cmd('', Command.Replace, { command_target: 'use state', command_replacement: 'use reducer', command_said: 'Replace use state with use reducer.' }),
    );
    expect(d.value).toBe('Wrap it in useState and call useReducer again.');
    expect(fx.command?.applied).toBe(true);
  });

  it('replaces plain words and keeps dictating where it was', () => {
    const d = take();
    d.handle(final('Use the cache for sessions.'));
    d.handle(cmd('Use the cache for sessions.', Command.Replace, { command_target: 'cache', command_replacement: 'Redis', command_said: 'Replace cache with Redis.' }));
    expect(d.value).toBe('Use the Redis for sessions.');
    d.handle(final('Use the cache for sessions. Then deploy.', { text: 'Then deploy.' }));
    expect(d.value).toBe('Use the Redis for sessions. Then deploy.');
  });

  it('dictates the sentence when the target is not in the draft', () => {
    const d = take('Hello.');
    const fx = d.handle(cmd('', Command.Delete, { command_target: 'feature flag', command_said: 'Remove the feature flag.' }));
    expect(d.value).toBe('Hello. Remove the feature flag.');
    expect(fx.command?.applied).toBe(false);
  });

  it('deletes a phrase and tidies spaces', () => {
    const d = take('Ship it really quickly today.');
    d.handle(cmd('', Command.Delete, { command_target: 'quickly', command_said: 'Delete quickly.' }));
    expect(d.value).toBe('Ship it really today.');
  });

  it('new line, new paragraph', () => {
    const d = take('First point.');
    d.handle(cmd('', Command.NewLine));
    d.handle(final('Second point.'));
    expect(d.value).toBe('First point.\nSecond point.');
    d.handle(cmd('Second point.', Command.NewParagraph));
    d.handle(final('Second point. Done.', { text: 'Done.' }));
    expect(d.value).toBe('First point.\nSecond point.\n\nDone.');
  });

  it('makes the take a list', () => {
    const d = take('Notes\n\n');
    const t = 'Before merging: run the tests, update the changelog and ping the planner.';
    d.handle(final(t, { text: t }));
    d.handle(cmd(t, Command.NumberedList));
    expect(d.value).toBe('Notes\n\nBefore merging:\n1. Run the tests\n2. Update the changelog\n3. Ping the planner');
  });

  it('scratch that undoes the last dictation', () => {
    const d = take('Start.');
    d.handle(final('One.'));
    d.handle(final('One. Two.', { text: 'Two.' }));
    expect(d.value).toBe('Start. One. Two.');
    d.handle(cmd('One. Two.', Command.Undo));
    expect(d.value).toBe('Start. One.');
    d.handle(final('One. Two. Three.', { text: 'Three.' }));
    expect(d.value).toBe('Start. One. Three.');
  });

  it('send it asks the host to send', () => {
    const d = take('Done');
    expect(d.handle(cmd('', Command.Send)).send).toBe(true);
  });
});

describe('suggestions', () => {
  it('underlines uncertain and rewritten words, offers what was heard and sound-alikes', () => {
    const d = take('', ['Redis', 'Postgres', 'kubectl']);
    d.handle(
      final('Move it to Postgres and check readies.', {
        text: 'Move it to Postgres and check readies.',
        words: [
          { text: 'Move', confidence: 0.9, flags: 0 },
          { text: 'it', confidence: 0.9, flags: 0 },
          { text: 'Redis,', confidence: 0.9, flags: WORD_REMOVED },
          { text: 'no', confidence: 0.9, flags: WORD_REMOVED },
          { text: 'to', confidence: 0.9, flags: 0 },
          { text: 'Postgres', confidence: 0.9, flags: 0, original: 'Redis, no wait, Postgres' },
          { text: 'and', confidence: 0.9, flags: 0 },
          { text: 'check', confidence: 0.9, flags: 0 },
          { text: 'readies.', confidence: 0.3, flags: WORD_UNCERTAIN },
        ],
      }),
    );
    const spans = d.liveSpans();
    expect(spans.map((s) => [s.kind, s.text, s.alternatives])).toEqual([
      ['corrected', 'Postgres', ['Redis, no wait, Postgres']],
      ['uncertain', 'readies', ['Redis']],
    ]);
    d.choose(spans[1].id, 'Redis');
    expect(d.value).toBe('Move it to Postgres and check Redis.');
    // Typing into a span drops it.
    d.setText(d.value.replace('Postgres', 'Postgress'));
    expect(d.liveSpans().map((s) => s.text)).toEqual(['Redis']);
  });
});

describe('spans across a take', () => {
  it('keep an earlier final underlined while later partials stream in', () => {
    const d = take('', ['Redis']);
    d.handle(final('Check readies.', { text: 'Check readies.', words: [{ text: 'Check', confidence: 0.9, flags: 0 }, { text: 'readies.', confidence: 0.3, flags: WORD_UNCERTAIN }] }));
    d.handle(partial('Check readies. Then'));
    d.handle(partial('Check readies. Then deploy'));
    expect(d.value).toBe('Check readies. Then deploy');
    expect(d.liveSpans().map((s) => s.text)).toEqual(['readies']);
  });
});

describe('helpers', () => {
  it('finds spoken identifiers', () => {
    expect(findSpoken('fix payments-service and useState.ts', 'payments service', 99)).toEqual({ start: 4, end: 20 });
    expect(findSpoken('call useState', 'use state', 99)).toEqual({ start: 5, end: 13 });
  });
  it('lists', () => {
    expect(listify('Buy milk. Call Sam.', false)).toBe('- Buy milk\n- Call Sam');
    expect(listify('just one thing', false)).toBeNull();
  });
  it('suggests sound-alike terms', () => {
    expect(suggestTerms('post grace', ['Postgres', 'Redis'])).toEqual(['Postgres']);
  });
});

describe('host edits during a take', () => {
  it('continue after the edit instead of writing over it', () => {
    const d = take();
    d.handle(final('Looks good.'));
    d.setText(''); // sent and cleared
    d.handle(partial('Looks good. Next'));
    expect(d.value).toBe('Next');
  });
});

describe('regressions', () => {
  it('"scratch that" brings back a selection the take replaced', () => {
    const d = new Draft('Hello old text.');
    d.caret = 6;
    d.startTake(9); // "old" selected
    d.handle(final('new'));
    expect(d.value).toBe('Hello new text.');
    d.handle(cmd('new', Command.Undo, { command_said: 'Scratch that.' }));
    expect(d.value).toBe('Hello old text.');
  });

  it('"new line" in the middle of text leaves no stray space', () => {
    const d = new Draft('abcdef');
    d.caret = 3;
    d.startTake();
    d.handle(final('hi'));
    expect(d.value).toBe('abc hi def');
    d.handle(cmd('hi', Command.NewLine, { command_said: 'New line.' }));
    expect(d.value).toBe('abc hi\ndef');
  });

  it('does not replace a short word that only sounds like the target', () => {
    const d = take('Look at the logs');
    const fx = d.handle(
      cmd('', Command.Replace, { command_target: 'it', command_replacement: 'Redis', command_said: 'Replace it with Redis.' }),
    );
    expect(fx.command?.applied).toBe(false);
    expect(d.value).toBe('Look at the logs Replace it with Redis.');
    expect(findSpoken('Look at the logs', 'it', 99)).toBeNull();
    expect(findSpoken('Fix it now', 'it', 99)).toEqual({ start: 4, end: 6 });
  });

  it('keeps going when the engine re-cases text that is already committed', () => {
    const d = take();
    d.handle(final('Hello world.'));
    d.handle(cmd('Hello world.', Command.Send, { command_said: 'Send it.' })); // commits the take so far
    d.handle(partial('Hello World. More'));
    expect(d.value).toBe('Hello world. More');
  });
});
