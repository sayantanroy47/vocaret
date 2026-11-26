/**
 * How people *say* written identifiers. Shared by vocabulary biasing and by
 * command grounding ("replace use state with use reducer" must find
 * `useState` in the draft).
 */

export const SYMBOL_WORDS: Record<string, string> = {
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
  '&': 'and',
  '$': 'dollar',
  '*': 'star',
};

/** Symbol words a speaker usually omits ("payments service" for payments-service). */
const DROPPABLE = new Set(['-', '_']);

export interface Piece {
  text: string; // lowercase spoken token
  from: number; // char offset in the source string
  to: number;
  symbol: boolean;
  droppable: boolean;
}

/**
 * Split an identifier into spoken pieces with source offsets:
 * "useState.ts" → use|state|dot|ts, "HTTPServer2" → http|server|2.
 */
export function splitIdentifier(src: string, base = 0): Piece[] {
  const pieces: Piece[] = [];
  const re = /\p{Lu}+(?=\p{Lu}\p{Ll})|\p{Lu}?\p{Ll}+|\p{Lu}+|\p{N}+|[^\p{L}\p{N}\s]/gu;
  let m: RegExpExecArray | null;
  while ((m = re.exec(src))) {
    const t = m[0];
    const from = base + m.index;
    const to = from + t.length;
    if (/^[\p{L}\p{N}]/u.test(t)) {
      pieces.push({ text: t.toLowerCase(), from, to, symbol: false, droppable: false });
    } else if (SYMBOL_WORDS[t]) {
      pieces.push({ text: SYMBOL_WORDS[t], from, to, symbol: true, droppable: DROPPABLE.has(t) });
    }
  }
  return pieces;
}

/** Spoken token sequences for a term, most literal first. */
export interface SpokenForm {
  tokens: string[];
  /** Contains a spoken symbol that is not optional ("dot", "slash", "at"). */
  explicit: boolean;
  /** The spoken symbol words that must be present for an explicit match. */
  symbols: string[];
}

export function spokenForms(term: string, kind?: string): SpokenForm[] {
  const pieces = splitIdentifier(term);
  const forms: SpokenForm[] = [];
  const add = (ps: Piece[]) => {
    if (!ps.length) return;
    const tokens = ps.map((p) => p.text);
    const key = tokens.join(' ');
    if (forms.some((f) => f.tokens.join(' ') === key)) return;
    const symbols = ps.filter((p) => p.symbol && !p.droppable).map((p) => p.text);
    forms.push({ tokens, explicit: symbols.length > 0, symbols });
  };

  add(pieces);
  // Without separators people skip ("payments service", "use state ts").
  add(pieces.filter((p) => !p.droppable));

  // Files are often referred to without their extension ("use state" for useState.ts),
  // but never mentions/commands without their sigil.
  if (kind === 'file' || (!kind && /\.[a-z0-9]{1,5}$/i.test(term))) {
    const dot = term.lastIndexOf('.');
    add(splitIdentifier(term.slice(0, dot)).filter((p) => !p.symbol));
  }
  return forms;
}
