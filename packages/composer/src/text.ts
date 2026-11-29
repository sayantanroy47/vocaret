/**
 * Text helpers: how people say identifiers, finding a spoken phrase in a
 * draft ("use state" finds `useState`), carrying an identifier's style over to
 * its replacement, sound-alike scoring for suggestions, and lists.
 */

/* ------------------------------------------------------------------ */
/*  Spoken identifiers                                                 */
/* ------------------------------------------------------------------ */

const SYMBOL_WORDS: Record<string, string> = {
  '.': 'dot',
  '/': 'slash',
  '\\': 'backslash',
  '-': 'dash',
  _: 'underscore',
  '@': 'at',
  '#': 'hash',
  ':': 'colon',
  '+': 'plus',
  '~': 'tilde',
  '$': 'dollar',
  '*': 'star',
};
/** Separators a speaker usually leaves out ("payments service" for payments-service). */
const DROPPABLE = new Set(['-', '_']);

export interface Piece {
  /** Lower-case spoken token. */
  text: string;
  /** Source offsets. */
  from: number;
  to: number;
  symbol: boolean;
  droppable: boolean;
}

/** Scripts written without spaces between words: each letter is its own piece. */
const UNSPACED = String.raw`\p{sc=Han}\p{scx=Hira}\p{scx=Kana}\p{sc=Thai}\p{sc=Lao}\p{sc=Khmer}\p{sc=Mymr}`;
const PIECE_RE = new RegExp(
  [
    // One letter of an unspaced script (with its combining marks): 数|据|库.
    String.raw`(?=\p{L})[${UNSPACED}]\p{M}*`,
    // Cased letters: camelCase and PascalCase boundaries, acronyms.
    String.raw`\p{Lu}+(?=\p{Lu}\p{Ll})`,
    String.raw`\p{Lu}?[\p{Ll}\p{M}]+`,
    String.raw`\p{Lu}[\p{Lu}\p{M}]*`,
    // Letters without case (Hangul, Arabic, Hebrew, Devanagari, ...): a run is a word.
    String.raw`(?:(?![${UNSPACED}])[\p{Lo}\p{Lm}\p{Lt}\p{M}])+`,
    String.raw`\p{N}+`,
    String.raw`[^\p{L}\p{N}\p{M}\s]`,
  ].join('|'),
  'gu',
);

/**
 * "useState.ts" -> use|state|dot|ts, "HTTPServer2" -> http|server|2,
 * "数据库" -> 数|据|库, "फ़ाइल" -> फ़ाइल.
 */
export function splitIdentifier(src: string, base = 0): Piece[] {
  const pieces: Piece[] = [];
  const re = new RegExp(PIECE_RE);
  let m: RegExpExecArray | null;
  while ((m = re.exec(src))) {
    const t = m[0];
    const from = base + m.index;
    const to = from + t.length;
    if (/^[\p{L}\p{N}\p{M}]/u.test(t)) pieces.push({ text: t.toLowerCase(), from, to, symbol: false, droppable: false });
    else if (SYMBOL_WORDS[t]) pieces.push({ text: SYMBOL_WORDS[t], from, to, symbol: true, droppable: DROPPABLE.has(t) });
  }
  return pieces;
}

/* ------------------------------------------------------------------ */
/*  Similarity                                                         */
/* ------------------------------------------------------------------ */

export function levenshtein(a: string, b: string): number {
  if (a === b) return 0;
  if (!a.length) return b.length;
  if (!b.length) return a.length;
  let prev = new Array<number>(b.length + 1);
  let cur = new Array<number>(b.length + 1);
  for (let j = 0; j <= b.length; j++) prev[j] = j;
  for (let i = 1; i <= a.length; i++) {
    cur[0] = i;
    for (let j = 1; j <= b.length; j++)
      cur[j] = Math.min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a.charCodeAt(i - 1) === b.charCodeAt(j - 1) ? 0 : 1));
    [prev, cur] = [cur, prev];
  }
  return prev[b.length];
}

/** 1 = identical, 0 = nothing in common. */
export function similarity(a: string, b: string): number {
  const max = Math.max(a.length, b.length);
  return max ? 1 - levenshtein(a, b) / max : 1;
}

/**
 * Sound key tuned for recognition confusions (the engine's vocabfix uses the
 * same rules): voiced/voiceless pairs collapse and non-initial vowels vanish,
 * so "readies" ~ "Redis" and "post grace" ~ "Postgres".
 */
export function phoneticKey(input: string): string {
  let s = input.toLowerCase().replace(/[^a-z0-9]/g, '');
  if (!s) return '';
  s = s
    .replace(/^(kn|gn|pn|ps)/, (m) => m[1])
    .replace(/^wr/, 'r')
    .replace(/^wh/, 'w')
    .replace(/^x/, 's')
    .replace(/x/g, 'ks')
    .replace(/sch/g, 'SK')
    .replace(/tch/g, 'X')
    .replace(/ch|sh/g, 'X')
    .replace(/ti(?=[ao])/g, 'X')
    .replace(/th/g, '0')
    .replace(/ph/g, 'F')
    .replace(/ck/g, 'K')
    .replace(/dg/g, 'J')
    .replace(/(?!^)gh/g, '')
    .replace(/c(?=[eiy])/g, 'S')
    .replace(/[cqkg]/g, 'K')
    .replace(/[zs]/g, 'S')
    .replace(/[vf]/g, 'F')
    .replace(/[dt]/g, 'T')
    .replace(/[bp]/g, 'P')
    .replace(/j/g, 'J')
    .replace(/l/g, 'L')
    .replace(/m/g, 'M')
    .replace(/n/g, 'N')
    .replace(/r/g, 'R')
    .replace(/[hwy](?![aeiou])/g, '');
  const first = /^[aeiouy]/.test(s) ? 'A' : '';
  s = (first + s.replace(/[aeiouyhw]/g, '')).toUpperCase();
  return s.replace(/(.)\1+/g, '$1');
}

const norm = (s: string) => s.toLowerCase().replace(/[^\p{L}\p{N}]+/gu, '');

/** Vocabulary terms that sound or look like `heard`, best first. */
export function suggestTerms(heard: string, vocabulary: readonly string[], max = 3): string[] {
  const h = norm(heard);
  if (h.length < 2) return [];
  const hp = phoneticKey(h);
  const scored: { term: string; score: number }[] = [];
  for (const term of vocabulary) {
    const t = norm(term);
    if (!t || t === h) continue;
    const s = similarity(h, t);
    const p = hp && phoneticKey(t) ? similarity(hp, phoneticKey(t)) : s;
    const score = Math.max(s, (s + p) / 2);
    if (score >= 0.55) scored.push({ term, score });
  }
  return scored.sort((a, b) => b.score - a.score).slice(0, max).map((x) => x.term);
}

/* ------------------------------------------------------------------ */
/*  Finding a spoken phrase in the draft                               */
/* ------------------------------------------------------------------ */

/**
 * Where the spoken words occur in `doc`. The draft is read as spoken pieces,
 * so "use state" matches `useState`, "payments service" matches
 * `payments-service` and "use state dot ts" matches `useState.ts`. The
 * occurrence closest before the caret wins, then the nearest after it.
 */
export function findSpoken(doc: string, spoken: string, caret: number): { start: number; end: number } | null {
  const target = spoken
    .split(/\s+/)
    .flatMap((w) => splitIdentifier(w).map((p) => p.text))
    .filter(Boolean);
  if (!target.length) return null;
  const pieces: Piece[] = [];
  const wordRe = /\S+/g;
  let m: RegExpExecArray | null;
  while ((m = wordRe.exec(doc))) pieces.push(...splitIdentifier(m[0], m.index));
  const tPhon = target.map(phoneticKey);
  const hits: { start: number; end: number; score: number }[] = [];
  for (let i = 0; i < pieces.length; i++) {
    let k = i;
    let score = 0;
    let matched = 0;
    for (let t = 0; t < target.length; t++) {
      while (k < pieces.length && pieces[k].droppable && pieces[k].text !== target[t]) k++;
      if (k >= pieces.length) break;
      const p = pieces[k].text;
      // Short words match exactly or not at all: "it" and "at" share a sound
      // key, and "Replace it with ..." must not rewrite an "at".
      if (target[t].length < 4 && p !== target[t]) break;
      const s = p === target[t] ? 1 : Math.max(similarity(p, target[t]), tPhon[t] && tPhon[t] === phoneticKey(p) ? 0.85 : 0);
      if (s < 0.75) break;
      score += s;
      matched++;
      k++;
    }
    if (matched === target.length) hits.push({ start: pieces[i].from, end: pieces[k - 1].to, score: score / target.length });
  }
  if (!hits.length) return null;
  const best = Math.max(...hits.map((h) => h.score));
  const good = hits.filter((h) => h.score >= Math.max(0.85, best - 0.05));
  const rank = (x: { start: number; end: number }) => (x.end <= caret ? caret - x.end : 1e6 + (x.start - caret));
  good.sort((a, b) => rank(a) - rank(b));
  return { start: good[0].start, end: good[0].end };
}

/** Grows [start, end) to the whole identifier(s) it touches ("use state" inside `useState.ts`). */
export function wholeWords(doc: string, start: number, end: number): { start: number; end: number } {
  let s = start;
  let e = end;
  while (s > 0 && /[\p{L}\p{N}\p{M}_]/u.test(doc[s - 1])) s--;
  while (e < doc.length && /[\p{L}\p{N}\p{M}_]/u.test(doc[e])) e++;
  return { start: s, end: e };
}

export type CaseStyle = 'camel' | 'pascal' | 'snake' | 'kebab' | 'constant' | 'other';

export function detectStyle(s: string): CaseStyle {
  if (/^[a-z][a-z0-9]*(?:[A-Z][a-z0-9]*)+$/.test(s)) return 'camel';
  if (/^(?:[A-Z][a-z0-9]+){2,}$/.test(s)) return 'pascal';
  if (/^[a-z0-9]+(?:_[a-z0-9]+)+$/.test(s)) return 'snake';
  if (/^[a-z0-9]+(?:-[a-z0-9]+)+$/.test(s)) return 'kebab';
  if (/^[A-Z0-9]+(?:_[A-Z0-9]+)+$/.test(s)) return 'constant';
  return 'other';
}

/** "use reducer" in the style of `useState` -> `useReducer`. */
export function applyStyle(spoken: string, style: CaseStyle): string {
  const parts = spoken
    .split(/\s+/)
    .flatMap((w) => splitIdentifier(w).filter((p) => !p.symbol).map((p) => p.text));
  if (!parts.length || style === 'other') return spoken;
  const cap = (w: string) => w.charAt(0).toUpperCase() + w.slice(1);
  switch (style) {
    case 'camel':
      return parts[0] + parts.slice(1).map(cap).join('');
    case 'pascal':
      return parts.map(cap).join('');
    case 'snake':
      return parts.join('_');
    case 'kebab':
      return parts.join('-');
    case 'constant':
      return parts.join('_').toUpperCase();
  }
}

/* ------------------------------------------------------------------ */
/*  Lists                                                              */
/* ------------------------------------------------------------------ */

/**
 * "Before merging: run the tests, update the changelog and ping the
 * planner." -> a lead line and one item per sentence, or per comma / "and"
 * when there is one sentence. Null when there are fewer than two items.
 */
export function listify(text: string, ordered: boolean): string | null {
  let lead = '';
  let body = text.trim();
  const colon = body.indexOf(':');
  if (colon > 0 && colon < body.length - 1 && !body.slice(0, colon).includes('\n')) {
    lead = body.slice(0, colon + 1).trim();
    body = body.slice(colon + 1);
  }
  let items = body
    .split(/(?<=[.!?])\s+|(?<=[。！？])\s*|\n+/)
    .map((s) => s.replace(/^\s*(?:[-*•]|\d+[.)])\s+/, '').trim())
    .filter(Boolean);
  if (items.length < 2) {
    items = body
      .replace(/[.!?。！？]+$/, '')
      .split(/\s*[,;，；、]\s*|\s+(?:and|or|then)\s+(?=\S)/i)
      .map((s) => s.replace(/^(?:and|or|then)\s+/i, '').trim())
      .filter(Boolean);
  }
  if (items.length < 2) return null;
  const lines = items.map(
    (it, i) => `${ordered ? `${i + 1}.` : '-'} ${it.replace(/[.,;。，；、]+$/, '').replace(/^\p{Ll}/u, (c) => c.toUpperCase())}`,
  );
  return (lead ? lead + '\n' : '') + lines.join('\n');
}

/* ------------------------------------------------------------------ */
/*  Edits                                                              */
/* ------------------------------------------------------------------ */

export interface Edit {
  start: number;
  /** Length removed from the old text. */
  removed: number;
  /** Length inserted. */
  inserted: number;
}

/** The single contiguous edit that turns `a` into `b` (common prefix and suffix). */
export function diffEdit(a: string, b: string): Edit | null {
  if (a === b) return null;
  let p = 0;
  const max = Math.min(a.length, b.length);
  while (p < max && a.charCodeAt(p) === b.charCodeAt(p)) p++;
  let s = 0;
  while (s < max - p && a.charCodeAt(a.length - 1 - s) === b.charCodeAt(b.length - 1 - s)) s++;
  return { start: p, removed: a.length - p - s, inserted: b.length - p - s };
}

/**
 * Two edits made to the same `base` at the same time, merged: `theirs`
 * (dictation) and `mine` (what the user typed, e.g. through an IME). Each is
 * the whole resulting text. Nothing either side inserted is lost or doubled:
 * where both touch the same place, the user's text goes after dictation's.
 * Returns the merged text and the end of the user's insertion in it.
 */
export function mergeEdits(base: string, theirs: string, mine: string): { value: string; caret: number } {
  const u = diffEdit(base, mine);
  const d = diffEdit(base, theirs);
  if (!u) return { value: theirs, caret: -1 };
  const ins = mine.slice(u.start, u.start + u.inserted);
  if (!d) return { value: mine, caret: u.start + u.inserted };
  const uEnd = u.start + u.removed;
  const dEnd = d.start + d.removed;
  const shift = d.inserted - d.removed;
  let start: number;
  let end: number;
  if (uEnd <= d.start && u.start < d.start) {
    start = u.start; // wholly before dictation's change
    end = uEnd;
  } else if (u.start >= dEnd) {
    start = u.start + shift; // after it (or at the same point: after it)
    end = uEnd + shift;
  } else {
    // Overlap: dictation's text stays; what the user removed outside it
    // goes; the user's text follows dictation's.
    const before = Math.max(0, d.start - u.start);
    const after = Math.max(0, uEnd - dEnd);
    let v = theirs;
    const dIns = d.start + d.inserted;
    v = v.slice(0, dIns) + ins + v.slice(dIns + after);
    v = v.slice(0, d.start - before) + v.slice(d.start);
    return { value: v, caret: dIns - before + ins.length };
  }
  return { value: theirs.slice(0, start) + ins + theirs.slice(end), caret: start + ins.length };
}

/** The UTF-16 offset in `text` of its first `bytes` UTF-8 bytes (e.g. `transcript_stable_bytes`). */
export function utf16Offset(text: string, bytes: number): number {
  let b = 0;
  let i = 0;
  while (i < text.length && b < bytes) {
    const c = text.codePointAt(i)!;
    b += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    i += c > 0xffff ? 2 : 1;
  }
  return i;
}

/* ------------------------------------------------------------------ */
/*  Spacing                                                            */
/* ------------------------------------------------------------------ */

const CJK = /[\p{sc=Han}\p{scx=Hira}\p{scx=Kana}　-〿＀-￯]/u;

/** Whether text starting with `next` needs a space after the character `before`. */
export function needsSpace(before: string | undefined, next: string | undefined): boolean {
  if (!before || !next || /\s/.test(before)) return false;
  if (/^[.,;:!?)\]}。，、；：！？）」』…]/u.test(next)) return false;
  // Chinese and Japanese are written without spaces.
  return !(CJK.test(before) && CJK.test(next[0]));
}
