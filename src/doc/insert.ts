import { COMMON_WORDS, capitalize, decapitalize } from '../text/tokens';

/** A collapsed caret inside a word moves to the word's end, so dictation never splits "fl|aky". */
export function snapCaret(doc: string, start: number, end: number): { start: number; end: number } {
  if (start !== end) return { start, end };
  const w = /[\p{L}\p{N}_'’-]/u;
  if (!(start > 0 && w.test(doc[start - 1]) && w.test(doc[start] ?? ''))) return { start, end };
  let p = start;
  while (p < doc.length && w.test(doc[p])) p++;
  return { start: p, end: p };
}

export interface Fitted {
  text: string;
  /** Characters prepended (a joining space) before the original text. */
  shift: number;
}

const OPENERS = /[\s([{"'“‘`/@#\-]$/;
const CLOSERS = /^[\s.,;:!?)\]}"'”’…]/;

/**
 * Fit dictated text into the draft at [start, end): spacing, sentence
 * casing, and the full stop Whisper adds to every utterance. Dictating
 * "Then deploy." in the middle of "We test | first" gives
 * "We test then deploy first", not "We testThen deploy. first".
 */
export function fitInsertion(doc: string, start: number, end: number, raw: string): Fitted {
  let text = raw;
  const before = doc.slice(0, start);
  const after = doc.slice(end);
  if (!text) return { text, shift: 0 };

  const beforeTrim = before.replace(/[ \t]+$/, '');
  const sentenceStart = beforeTrim === '' || /[.!?…:]["')\]]*$/.test(beforeTrim) || /\n$/.test(beforeTrim);
  const midSentence = !sentenceStart;

  if (sentenceStart) text = capitalize(text);
  else {
    const first = text.match(/^\P{L}*(\p{L}[\p{L}'’]*)/u)?.[1] ?? '';
    // Lowercase only words ASR capitalised for being first; keep names and "I".
    if (first && first !== 'I' && /^\p{Lu}[\p{Ll}'’]*$/u.test(first) && COMMON_WORDS.has(first.toLowerCase().replace('’', "'"))) text = decapitalize(text);
  }

  // Continuing into existing text: drop the terminal full stop.
  const afterTrim = after.replace(/^[ \t]+/, '');
  if (afterTrim && /^\p{Ll}/u.test(afterTrim) && /[.]$/.test(text) && !/\.\.$/.test(text)) text = text.slice(0, -1);
  // Inserting before punctuation that already ends the sentence.
  if (/^[.!?]/.test(afterTrim) && /[.!?]$/.test(text)) text = text.slice(0, -1);
  if (/^,/.test(afterTrim) && /[.,]$/.test(text) && midSentence) text = text.slice(0, -1);

  let shift = 0;
  if (before && !OPENERS.test(before) && !CLOSERS.test(text)) {
    text = ' ' + text;
    shift = 1;
  }
  if (after && !/^\s/.test(after) && !CLOSERS.test(after) && !/\s$/.test(text)) text += ' ';
  return { text, shift };
}
