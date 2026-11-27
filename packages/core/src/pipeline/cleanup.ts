import { capitalize, COMMON_WORDS, decapitalize, endsSentence, FUNCTION_WORDS, norm, surface, toToks, type Tok } from '../text/tokens';
import type { Word } from '../types';

export interface CleanupOptions {
  /** 'safe' drops um/uh/er…; 'aggressive' also drops comma-fenced "you know", "like", "I mean". */
  fillers?: 'safe' | 'aggressive' | false;
  repetitions?: boolean;
  /** Apply spoken self-corrections ("Redis, no wait, Postgres" → "Postgres"). */
  repairs?: boolean;
}

const SAFE_FILLERS = new Set(['um', 'umm', 'uh', 'uhh', 'uhm', 'er', 'erm', 'ah', 'ahh', 'hmm', 'hm', 'mm', 'mmm', 'eh']);
const AGGRESSIVE_PHRASES = [['you', 'know'], ['i', 'mean'], ['like'], ['sort', 'of'], ['kind', 'of'], ['basically']];
/** Doubled words that are often intentional. */
const KEEP_DOUBLE = new Set(['had', 'that', 'very', 'no', 'yes', 'bye', 'really', 'ha', 'so', 'go', 'is', 'knock', 'there', 'well', 'now']);
/** Spoken symbols are often doubled on purpose ("dash dash watch", "dot dot slash"). */
const SYMBOL_WORDS = new Set(['dash', 'minus', 'hyphen', 'dot', 'slash', 'backslash', 'underscore', 'tilde']);

/* ------------------------------------------------------------------ */
/*  Fillers & stutters                                                 */
/* ------------------------------------------------------------------ */

/** Remove tokens [i, j) while keeping sentence punctuation and capitalisation sane. */
function removeRange(toks: Tok[], i: number, j: number): Tok[] {
  const removed = toks.slice(i, j);
  const before = toks[i - 1];
  const after = toks[j];
  const lastRemoved = removed[removed.length - 1];
  const sentenceInitial = i === 0 || endsSentence(before);
  const out = [...toks.slice(0, i), ...toks.slice(j)];
  // "…done. Um." → keep the full stop on the previous word
  if (endsSentence(lastRemoved) && before && !before.trail) before.trail = lastRemoved.trail.replace(/[,;:]/g, '');
  // "on, uh, CI" → "on CI": commas that only fenced the filler go with it
  else if (before && /^,$/.test(before.trail) && /^,?$/.test(lastRemoved.trail) && after && !sentenceInitial) before.trail = '';
  if (sentenceInitial && after && /^\p{Lu}/u.test(removed[0].core)) after.core = capitalize(after.core);
  if (after && removed[0].lead && !after.lead) after.lead = removed[0].lead;
  return out;
}

export function dropFillers(toks: Tok[], mode: 'safe' | 'aggressive'): Tok[] {
  let out = toks;
  for (let i = 0; i < out.length; i++) {
    if (SAFE_FILLERS.has(norm(out[i].core)) && !out[i].tag) {
      out = removeRange(out, i, i + 1);
      i--;
    }
  }
  if (mode !== 'aggressive') return out;
  for (let i = 0; i < out.length; i++) {
    for (const ph of AGGRESSIVE_PHRASES) {
      const j = i + ph.length;
      if (j > out.length) continue;
      if (!ph.every((w, k) => norm(out[i + k].core) === w)) continue;
      // Only when fenced by punctuation or sentence edges — "I like it" must survive.
      const fencedLeft = i === 0 || /[,;:.!?]/.test(out[i - 1].trail);
      const fencedRight = /[,;:.!?]/.test(out[j - 1].trail) || j === out.length;
      if (fencedLeft && fencedRight) {
        out = removeRange(out, i, j);
        i--;
        break;
      }
    }
  }
  return out;
}

export function collapseRepeats(toks: Tok[]): Tok[] {
  const out: Tok[] = [];
  for (let i = 0; i < toks.length; i++) {
    const t = toks[i];
    const prev = out[out.length - 1];
    const n = norm(t.core);
    if (prev && n && norm(prev.core) === n && !/[.!?;:]/.test(prev.trail) && !KEEP_DOUBLE.has(n) && !SYMBOL_WORDS.has(n)) {
      // "I, I think" / "the the" → keep the later one (it usually has the better casing/punct)
      if (/^\p{Lu}/u.test(prev.core)) t.core = capitalize(t.core);
      t.lead = prev.lead || t.lead;
      out[out.length - 1] = t;
      continue;
    }
    // bigram stutter: "in the in the" → "in the"
    if (out.length >= 2 && i + 1 < toks.length) {
      const a = out[out.length - 2];
      const b = out[out.length - 1];
      const c = toks[i];
      const d = toks[i + 1];
      if (norm(a.core) === norm(c.core) && norm(b.core) === norm(d.core) && n && !a.trail && !b.trail.match(/[.!?]/) && !SYMBOL_WORDS.has(n)) {
        i++; // skip c and d
        b.trail = d.trail;
        continue;
      }
    }
    out.push(t);
  }
  return out;
}

/* ------------------------------------------------------------------ */
/*  Spoken self-repair                                                 */
/* ------------------------------------------------------------------ */

/**
 * `cross`: the cue may start a new sentence and still repair the end of the
 * previous one. Engines punctuate the pause before a correction as a full
 * stop ("…to Redis. No, wait, Postgres."), and a pause long enough can even
 * split it into a separate utterance.
 */
type Cue = { words: string[]; strong: boolean; cross: boolean };

// "No, no." answers a question; "Make that a list." is a command.
const NO_CROSS = new Set(['no no', 'make that', 'or rather']);

const CUES: Cue[] = [
  ['no', 'wait', 'actually'],
  ['no', 'wait'],
  ['wait', 'no'],
  ['no', 'no'],
  ['no', 'actually'],
  ['actually', 'no'],
  ['sorry', 'i', 'mean'],
  ['no', 'i', 'mean'],
  ['i', 'meant'],
  ['or', 'rather'],
  ['scratch', 'that'],
  ['correction'],
  ['make', 'that'],
  ['oops'],
]
  .map((words) => ({ words, strong: true, cross: !NO_CROSS.has(words.join(' ')) }))
  .concat([['actually'], ['i', 'mean'], ['sorry'], ['rather'], ['no']].map((words) => ({ words, strong: false, cross: false })))
  .sort((a, b) => b.words.length - a.words.length);

const NUMBER_WORDS = new Set(
  'zero one two three four five six seven eight nine ten eleven twelve fifteen twenty thirty forty fifty sixty seventy eighty ninety hundred thousand million first second third fourth fifth'.split(' '),
);

const isNumeric = (t: Tok) => /\d/.test(t.core) || NUMBER_WORDS.has(norm(t.core));
const isCapitalised = (t: Tok, sentenceInitial: boolean) => !sentenceInitial && /^\p{Lu}/u.test(t.core);

export interface RepairNote {
  removed: string;
  replacement: string;
}

/**
 * Detect "reparandum — cue — repair" and keep only the repair:
 *   "use Redis, no wait, actually Postgres for sessions" → "use Postgres for sessions"
 *   "meet on Tuesday, no wait, on Wednesday"            → "meet on Wednesday"
 *   "set it to 30 seconds, sorry, 60 seconds"           → "set it to 60 seconds"
 *
 * Weak cues ("actually", "sorry", "I mean", "no") also need evidence of a
 * repair: a pause or comma before the cue, and a parallel shape between the
 * replaced words and the repair (anchor word, numbers, names, vocab terms),
 * so "it works, actually, pretty well" is left alone.
 *
 * The repaired token keeps what was said as an alternative, so a wrong guess
 * is one click from being undone.
 */
export function applyRepairs(input: Tok[], notes: RepairNote[] = []): Tok[] {
  let toks = input;
  for (let guard = 0; guard < 6; guard++) {
    const next = repairOnce(toks, notes);
    if (!next) break;
    toks = next;
  }
  return toks;
}

function matchCue(toks: Tok[], at: number): Cue | null {
  for (const cue of CUES) {
    if (at + cue.words.length > toks.length) continue;
    let ok = true;
    for (let k = 0; k < cue.words.length; k++) {
      const t = toks[at + k];
      if (norm(t.core) !== cue.words[k] || t.tag) {
        ok = false;
        break;
      }
      // a sentence break inside the cue ends it ("No. Wait." is still one cue)
      if (k < cue.words.length - 1 && /[.!?]/.test(t.trail) && !cue.cross) {
        ok = false;
        break;
      }
    }
    if (!ok) continue;
    // "make that a list" is a command, not a repair
    if (cue.words.join(' ') === 'make that') {
      const nx = toks.slice(at + 2, at + 5).map((t) => norm(t.core)).join(' ');
      if (/^(a|an|into)\b/.test(nx)) continue;
    }
    return cue;
  }
  return null;
}

function pauseBefore(toks: Tok[], at: number): boolean {
  const prev = toks[at - 1];
  const cur = toks[at];
  if (!prev) return false;
  if (/[,;:—–-]/.test(prev.trail) || /[—–]/.test(cur.lead)) return true;
  if (prev.end !== undefined && cur.start !== undefined) return cur.start - prev.end >= 0.25;
  return false;
}

function repairOnce(toks: Tok[], notes: RepairNote[]): Tok[] | null {
  let sentenceStart = 0;
  for (let c = 0; c < toks.length; c++) {
    if (c > 0 && endsSentence(toks[c - 1])) sentenceStart = c;
    const cue = matchCue(toks, c);
    if (!cue) continue;

    const m = cue.words.length;
    let scope = sentenceStart;
    if (c - sentenceStart < 1) {
      // Cue opens a sentence: it may repair the end of the previous one,
      // unless that was a question ("Is it ready? No wait, …" is an answer).
      if (!cue.cross || c === 0 || /\?/.test(toks[c - 1].trail)) continue;
      scope = c - 1;
      while (scope > 0 && !endsSentence(toks[scope - 1])) scope--;
    }

    // the repair runs to the end of the sentence
    const Y = toks.slice(c + m, findSentenceEnd(toks, c + m) + 1);
    if (!Y.length) continue;

    // head of the repair: leading content words up to a function word or comma
    let h = 1;
    while (h < Y.length && !/[,;:]/.test(Y[h - 1].trail) && !FUNCTION_WORDS.has(norm(Y[h].core))) h++;
    if (h > 4) h = Math.min(h, 4);

    // anchor: the repair restarts from a word that was already said ("on Tuesday… on Wednesday")
    let anchor = -1;
    const y0 = norm(Y[0].core);
    if (Y.length >= 2 || !FUNCTION_WORDS.has(y0)) {
      for (let k = c - 1; k >= scope; k--) {
        if (norm(toks[k].core) === y0) {
          anchor = k;
          break;
        }
      }
    }
    const from = anchor >= 0 ? anchor : Math.max(scope, c - h);
    const reparandum = toks.slice(from, c);
    if (!reparandum.length) continue;

    if (!cue.strong) {
      if (!pauseBefore(toks, c)) continue;
      const head = Y.slice(0, h);
      const sentenceInitialFrom = from === scope;
      const parallel =
        anchor >= 0 ||
        (isNumeric(reparandum[0]) && isNumeric(head[0])) ||
        (isCapitalised(reparandum[0], sentenceInitialFrom) && /^\p{Lu}/u.test(head[0].core)) ||
        (!!reparandum[0].tag && !!head[0].tag);
      if (!parallel) continue;
      // "no" alone is far too common; it needs a name/number/vocab on both sides
      if (cue.words.length === 1 && cue.words[0] === 'no' && anchor >= 0) continue;
    }

    const removedText = reparandum.map(surface).join(' ');
    const rawText = toks.slice(from, c + m + Math.min(h, Y.length)).map((t) => t.core).join(' ');
    const replacementText = Y.slice(0, h).map((t) => t.core).join(' ');
    notes.push({ removed: removedText, replacement: replacementText });

    const firstY = { ...Y[0] };
    if (from === scope && /^\p{Lu}/u.test(toks[from].core)) firstY.core = capitalize(firstY.core);
    // "…on Tuesday. No, wait. On Wednesday." → "on", not "On", mid-sentence
    else if (from > scope && endsSentence(toks[c + m - 1]) && !firstY.tag && COMMON_WORDS.has(norm(firstY.core)))
      firstY.core = decapitalize(firstY.core);
    firstY.lead = toks[from].lead || firstY.lead;
    // Tag the repaired head so the user can restore what they first said.
    const headOriginal = reparandum.map((t) => t.core).join(' ');
    const prior = h === 1 && firstY.tag ? firstY.tag.alternatives : [];
    firstY.tag = {
      kind: 'repair',
      original: rawText,
      alternatives: [headOriginal, ...prior.filter((a) => a !== headOriginal)],
      confidence: cue.strong ? 0.75 : 0.6,
      span: Math.min(h, Y.length),
    };
    const tagged: Tok[] = [firstY, ...Y.slice(1)];

    return [...toks.slice(0, from), ...tagged, ...toks.slice(c + m + Y.length)];
  }
  return null;
}

function findSentenceEnd(toks: Tok[], from: number): number {
  for (let k = from; k < toks.length; k++) if (endsSentence(toks[k])) return k;
  return toks.length - 1;
}

/**
 * True when an utterance opens with a correction cue that can reach back into
 * text dictated before it ("No wait, actually Postgres."). The session uses
 * this to re-run the previous utterance and this one together.
 */
export function startsWithRepairCue(words: Word[]): boolean {
  const toks = toToks(words);
  let i = 0;
  while (i < toks.length && SAFE_FILLERS.has(norm(toks[i].core))) i++;
  const cue = matchCue(toks, i);
  return !!cue && cue.cross && i + cue.words.length < toks.length;
}
