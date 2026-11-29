import { describe, expect, it } from 'vitest';
import {
  Command,
  Draft,
  findSpoken,
  listify,
  splitIdentifier,
  suggestTerms,
  utf16Offset,
  WORD_REMOVED,
  WORD_UNCERTAIN,
  type EngineEvent,
} from '../src';
import { mergeEdits } from '../src/text';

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

  it('applies a correction to an utterance that a voice command had already committed', () => {
    const d = take();
    d.handle(final('Meet on Tuesday.'));
    d.handle(cmd('Meet on Tuesday.', Command.NewLine));
    d.handle(partial('Meet on Tuesday. No wait'));
    expect(d.value).toBe('Meet on Tuesday.\nNo wait');
    // "No wait, Wednesday.": the engine's transcript is now the corrected sentence.
    d.handle(final('Meet on Wednesday.', { join: 4, text: 'Meet on Wednesday.' }));
    expect(d.value).toBe('Meet on Wednesday.\n');
    d.handle(final('Meet on Wednesday. At noon.', { text: 'At noon.' }));
    expect(d.value).toBe('Meet on Wednesday.\nAt noon.');
  });

  it('leaves the draft alone when the committed text was edited before the correction', () => {
    const d = take();
    d.handle(final('Meet on Tuesday.'));
    d.handle(cmd('Meet on Tuesday.', Command.NewLine));
    d.setText('Meet on Friday.\n'); // the user changed it by hand
    d.handle(final('Meet on Wednesday.', { join: 4, text: 'Meet on Wednesday.' }));
    expect(d.value).toBe('Meet on Friday.\n');
    d.handle(final('Meet on Wednesday. At noon.', { text: 'At noon.' }));
    expect(d.value).toBe('Meet on Friday.\nAt noon.');
  });

  it('dictates in the middle of text', () => {
    const d = new Draft('Hello world');
    d.caret = 5;
    d.startTake();
    d.handle(final('there'));
    expect(d.value).toBe('Hello there world');
  });

  it('removes a cancelled take, and "scratch that" cannot bring it back', () => {
    const d = take('Plan:');
    d.handle(final('Move sessions to Postgres.'));
    d.handle(partial('Move sessions to Postgres. And then'));
    expect(d.value).toBe('Plan: Move sessions to Postgres. And then');
    d.handle({ kind: 'cancelled' });
    expect(d.value).toBe('Plan:');
    expect(d.caret).toBe(5);
    expect(d.takeActive).toBe(false);
    expect(d.canUndo).toBe(false);
  });

  it('keeps what a voice command committed when the take is cancelled', () => {
    const d = take();
    d.handle(final('First point.'));
    d.handle(cmd('First point.', Command.NewLine));
    d.handle(partial('First point. Second'));
    expect(d.value).toBe('First point.\nSecond');
    d.handle({ kind: 'cancelled' });
    expect(d.value).toBe('First point.\n');
  });

  it('keeps earlier undo steps when a take is cancelled', () => {
    const d = take();
    d.handle(final('One.'));
    d.handle({ kind: 'finished' });
    d.startTake();
    d.handle(final('Two.'));
    d.handle({ kind: 'cancelled' });
    expect(d.value).toBe('One.');
    expect(d.canUndo).toBe(true);
    d.startTake();
    d.handle(cmd('', Command.Undo));
    expect(d.value).toBe('');
  });

  it('starts a take requested before the previous one finished after it, not over it', () => {
    const d = take();
    d.handle(partial('Hello'));
    // The mic was turned off and on again; the first take's final is still to come.
    d.startTake();
    d.handle(final('Hello.'));
    expect(d.value).toBe('Hello.');
    d.handle({ kind: 'finished' });
    expect(d.takeActive).toBe(true);
    d.handle(final('Again.'));
    expect(d.value).toBe('Hello. Again.');
    d.handle({ kind: 'finished' });
    expect(d.takeActive).toBe(false);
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

describe('typing right after the live text', () => {
  it('dictation continues after it, and the closing punctuation stays with the dictated words', () => {
    const d = take();
    d.handle(partial('Hello world'));
    d.setText('Hello world 42', 14); // the user typed after the live text
    d.handle(final('Hello world.'));
    expect(d.value).toBe('Hello world. 42');
    d.handle(partial('Hello world. Next'));
    expect(d.value).toBe('Hello world. 42 Next');
  });
});

describe('commands option', () => {
  const send = (said = 'Send it.') => cmd('', Command.Send, { command_said: said });

  it('applies every command by default', () => {
    const d = take('Done');
    expect(d.commands).toBe(true);
    expect(d.handle(send()).send).toBe(true);
  });

  it('false dictates every command sentence instead, with the usual spacing', () => {
    const d = new Draft('Done', { commands: false });
    d.startTake();
    const fx = d.handle(send());
    expect(fx.send).toBeUndefined();
    expect(fx.command).toEqual({ kind: Command.Send, applied: false, label: 'Send is turned off', dictated: true, disabled: true });
    expect(d.value).toBe('Done Send it.');
    // Dictation continues after it.
    d.handle(final('Then more.', { text: 'Then more.' }));
    expect(d.value).toBe('Done Send it. Then more.');
  });

  it('a list applies only those commands', () => {
    const d = new Draft('First.', { commands: [Command.NewLine] });
    d.startTake();
    expect(d.handle(cmd('', Command.NewLine, { command_said: 'New line.' })).command?.applied).toBe(true);
    expect(d.value).toBe('First.\n');
    const fx = d.handle(send());
    expect(fx.send).toBeUndefined();
    expect(fx.command?.disabled).toBe(true);
    expect(d.value).toBe('First.\nSend it.');
    expect(d.commandEnabled(Command.NewLine)).toBe(true);
    expect(d.commandEnabled(Command.Send)).toBe(false);
  });

  it('can change at run time, and a dictated command can be scratched', () => {
    const d = new Draft('abc def');
    d.caret = 3;
    d.startTake();
    d.commands = [Command.Undo];
    d.handle(send()); // mid-text: a space on both sides
    expect(d.value).toBe('abc Send it. def');
    d.handle(cmd('', Command.Undo, { command_said: 'Scratch that.' }));
    expect(d.value).toBe('abc def');
  });

  it('says when a fallback was dictated', () => {
    const d = take('Hello.');
    const fx = d.handle(cmd('', Command.Delete, { command_target: 'feature flag', command_said: 'Remove the feature flag.' }));
    expect(fx.command).toMatchObject({ applied: false, dictated: true });
    expect(fx.command?.disabled).toBeUndefined();
  });
});

describe('liveRange', () => {
  const p = (transcript: string, stable: string): EngineEvent => ({
    kind: 'partial',
    text: transcript,
    transcript,
    transcript_stable_bytes: new TextEncoder().encode(stable).length,
  });

  it('is the live take text, with the settled prefix counted in UTF-8 bytes', () => {
    const d = take('Plan:');
    expect(d.liveRange()).toBeNull();
    d.handle(p('Café über façade', 'Café über '));
    expect(d.value).toBe('Plan: Café über façade');
    const r = d.liveRange()!;
    expect(d.value.slice(r.start, r.end)).toBe('Café über façade');
    expect(d.value.slice(r.start, r.settled)).toBe('Café über ');
    expect(d.value.slice(r.settled, r.end)).toBe('façade');
  });

  it('handles characters outside the BMP and CJK', () => {
    const d = take();
    d.handle(p('数据 🚀 ok', '数据 🚀 '));
    const r = d.liveRange()!;
    expect(d.value.slice(r.settled, r.end)).toBe('ok');
  });

  it('a partial without a stable count is all unsettled, a final all settled', () => {
    const d = take();
    d.handle(partial('Move sessions'));
    expect(d.liveRange()).toEqual({ start: 0, settled: 0, end: 13 });
    d.handle(final('Move sessions.'));
    expect(d.liveRange()).toEqual({ start: 0, settled: 14, end: 14 });
  });

  it('only covers text after the last command, and is gone when the take ends', () => {
    const d = take();
    d.handle(final('One.'));
    d.handle(cmd('One.', Command.NewLine));
    expect(d.liveRange()).toBeNull();
    d.handle(p('One. Two', 'One. '));
    const r = d.liveRange()!;
    expect(d.value.slice(r.start, r.end)).toBe('Two');
    expect(r.settled).toBe(r.start);
    d.handle({ kind: 'finished' });
    expect(d.liveRange()).toBeNull();
  });

  it('is gone after the user edits the live text', () => {
    const d = take();
    d.handle(partial('Hello wor'));
    d.setText('Hello wo');
    expect(d.liveRange()).toBeNull();
  });
});

describe('scratch that after the draft changed under it', () => {
  it('does not bring back a draft that was sent (cleared) during the take', () => {
    const d = take();
    d.handle(final('Looks good.'));
    d.setText(''); // the host sent the message
    d.handle(final('Looks good. Next one.', { text: 'Next one.' }));
    expect(d.value).toBe('Next one.');
    d.handle(cmd('Looks good. Next one.', Command.Undo));
    expect(d.value).toBe('');
    const fx = d.handle(cmd('Looks good. Next one.', Command.Undo));
    expect(fx.command?.applied).toBe(false);
    expect(d.value).toBe('');
  });

  it('does not bring back text from before a clear in an earlier take', () => {
    const d = new Draft('Old message.');
    d.startTake();
    d.handle(final('More.'));
    d.handle({ kind: 'finished' });
    d.setText(''); // sent
    d.startTake();
    d.handle(final('New.'));
    d.handle(cmd('New.', Command.Undo));
    expect(d.value).toBe('');
    expect(d.handle(cmd('New.', Command.Undo)).command?.applied).toBe(false);
    expect(d.value).toBe('');
  });

  it('keeps what the user typed since, when it is elsewhere', () => {
    const d = take('Hello.');
    d.handle(final('One.'));
    expect(d.value).toBe('Hello. One.');
    d.setText('Oh, Hello. One.', 4); // typed at the start
    d.handle(cmd('One.', Command.Undo));
    expect(d.value).toBe('Oh, Hello.');
  });

  it('drops a step the user edited into', () => {
    const d = take('Hello.');
    d.handle(final('One two.'));
    d.setText('Hello. One three.'); // edited the dictated words
    const fx = d.handle(cmd('One two.', Command.Undo));
    expect(fx.command?.applied).toBe(false);
    expect(d.value).toBe('Hello. One three.');
  });

  it('"clear everything" can still be scratched', () => {
    const d = take('Keep this.');
    d.handle(cmd('', Command.Clear));
    expect(d.value).toBe('');
    d.handle(cmd('', Command.Undo));
    expect(d.value).toBe('Keep this.');
  });
});

describe('CJK and other scripts', () => {
  it('no spaces between CJK sentences', () => {
    const d = take('你好。');
    d.handle(final('再见。'));
    expect(d.value).toBe('你好。再见。');
  });

  it('deletes the last sentence at a CJK terminator', () => {
    const d = take('第一句。第二句！');
    d.handle(cmd('', Command.DeleteLastSentence));
    expect(d.value).toBe('第一句。');
  });

  it('splits lists at CJK terminators and commas', () => {
    expect(listify('买牛奶。打电话给山姆！', false)).toBe('- 买牛奶\n- 打电话给山姆！');
    expect(listify('买牛奶，打电话、洗碗', true)).toBe('1. 买牛奶\n2. 打电话\n3. 洗碗');
  });

  it('finds targets in scripts without case', () => {
    expect(findSpoken('使用数据库。', '数据库', 99)).toEqual({ start: 2, end: 5 });
    expect(findSpoken('キャッシュを消す', 'キャッシュ', 99)).toEqual({ start: 0, end: 5 });
    expect(findSpoken('Redis 캐시 삭제', '캐시', 99)).toEqual({ start: 6, end: 8 });
    expect(findSpoken('احذف الملف القديم', 'الملف', 99)).toEqual({ start: 5, end: 10 });
    expect(findSpoken('फ़ाइल हटाओ', 'फ़ाइल', 99)).toEqual({ start: 0, end: 'फ़ाइल'.length });
    expect(splitIdentifier('数据库').map((p) => p.text)).toEqual(['数', '据', '库']);
    expect(splitIdentifier('हिन्दी').map((p) => p.text)).toEqual(['हिन्दी']);
  });

  it('replaces and deletes CJK and Hangul targets', () => {
    const d = take('使用数据库。');
    d.handle(cmd('', Command.Replace, { command_target: '数据库', command_replacement: 'Redis', command_said: '把数据库换成Redis。' }));
    expect(d.value).toBe('使用Redis。');
    const e = take('Redis 캐시 삭제');
    e.handle(cmd('', Command.Delete, { command_target: '캐시', command_said: '캐시 지워.' }));
    expect(e.value).toBe('Redis 삭제');
  });
});

describe('choose', () => {
  it('keeps the caret where it was', () => {
    const d = take('', ['Redis']);
    d.handle(
      final('Check readies now.', {
        words: [
          { text: 'Check', confidence: 0.9, flags: 0 },
          { text: 'readies', confidence: 0.3, flags: WORD_UNCERTAIN },
          { text: 'now.', confidence: 0.9, flags: 0 },
        ],
      }),
    );
    d.handle({ kind: 'finished' });
    d.caret = 1;
    d.choose(d.liveSpans()[0].id, 'Redis');
    expect(d.value).toBe('Check Redis now.');
    expect(d.caret).toBe(1);
    d.caret = d.value.length;
    d.choose(d.liveSpans()[0].id, 'readies');
    expect(d.caret).toBe('Check readies now.'.length);
  });

  it('survives the rest of the take', () => {
    const words = [
      { text: 'Check', confidence: 0.9, flags: 0 },
      { text: 'readies', confidence: 0.3, flags: WORD_UNCERTAIN },
      { text: 'now.', confidence: 0.9, flags: 0 },
    ];
    // A shorter and a longer alternative: both change the length of the live text.
    for (const [alt, want] of [
      ['Redis', 'Check Redis now.'],
      ['the readiness probe', 'Check the readiness probe now.'],
    ]) {
      const d = take('', ['Redis']);
      d.handle(final('Check readies now.', { words }));
      d.choose(d.liveSpans()[0].id, alt);
      expect(d.value).toBe(want);
      d.handle(partial('Check readies now. Then ship'));
      expect(d.value).toBe(`${want} Then ship`);
      d.handle(final('Check readies now. Then ship it.', { text: 'Then ship it.' }));
      d.handle({ kind: 'finished' });
      expect(d.value).toBe(`${want} Then ship it.`);
    }
  });
});

describe('text helpers', () => {
  it('utf16Offset', () => {
    expect(utf16Offset('Café!', 5)).toBe(4);
    expect(utf16Offset('a🚀b', 5)).toBe(3);
    expect(utf16Offset('数据', 3)).toBe(1);
    expect(utf16Offset('ab', 99)).toBe(2);
  });

  it('mergeEdits: both sides survive, the user after dictation at the same point', () => {
    expect(mergeEdits('ab', 'ab DICT', 'X ab')).toEqual({ value: 'X ab DICT', caret: 2 });
    expect(mergeEdits('ab cd', 'ab DICT cd', 'ab cd 日本')).toEqual({ value: 'ab DICT cd 日本', caret: 13 });
    expect(mergeEdits('Hello wor', 'Hello world', 'Hello wor日本')).toEqual({ value: 'Hello world日本', caret: 13 });
    // The user replaced a selection that dictation also changed: nothing doubled.
    expect(mergeEdits('one two three', 'one TWO three', 'one 日 three')).toEqual({ value: 'one TWO日 three', caret: 8 });
    // Nothing composed / nothing dictated.
    expect(mergeEdits('ab', 'abc', 'ab').value).toBe('abc');
    expect(mergeEdits('ab', 'ab', 'a日b')).toEqual({ value: 'a日b', caret: 2 });
  });
});
