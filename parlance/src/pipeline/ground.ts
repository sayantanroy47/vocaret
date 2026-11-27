import { phoneticKey } from '../text/phonetic';
import { similarity } from '../text/similarity';
import { norm } from '../text/tokens';
import { splitIdentifier, type Piece } from './spoken';

/**
 * Find a spoken phrase in the draft. The draft is indexed as spoken
 * pieces, so "use state" matches `useState`, "payments service" matches
 * `payments-service`, and "use state dot ts" matches `useState.ts`.
 * The occurrence closest before the caret wins.
 */
export function findSpoken(
  doc: string,
  spoken: string[],
  caret: number,
): { start: number; end: number; exact: boolean } | null {
  const target = spoken.flatMap((w) => splitIdentifier(w).map((p) => p.text)).filter(Boolean);
  if (!target.length) return null;

  const pieces: Piece[] = [];
  const wordRe = /\S+/g;
  let m: RegExpExecArray | null;
  while ((m = wordRe.exec(doc))) pieces.push(...splitIdentifier(m[0], m.index));
  if (!pieces.length) return null;

  type Hit = { start: number; end: number; score: number };
  const hits: Hit[] = [];
  const tPhon = target.map(phoneticKey);

  for (let i = 0; i < pieces.length; i++) {
    // allow skipping droppable separators ("-", "_") inside the doc
    let k = i;
    let score = 0;
    let matched = 0;
    for (let t = 0; t < target.length; t++) {
      while (k < pieces.length && pieces[k].droppable && pieces[k].text !== target[t]) k++;
      if (k >= pieces.length) break;
      const p = pieces[k].text;
      const s = p === target[t] ? 1 : Math.max(similarity(p, target[t]), tPhon[t] && tPhon[t] === phoneticKey(p) ? 0.85 : 0);
      if (s < 0.75) break;
      score += s;
      matched++;
      k++;
    }
    if (matched !== target.length) continue;
    hits.push({ start: pieces[i].from, end: pieces[k - 1].to, score: score / target.length });
  }
  if (!hits.length) return null;

  const best = Math.max(...hits.map((h) => h.score));
  const good = hits.filter((h) => h.score >= Math.max(0.85, best - 0.05));
  good.sort((a, b) => rank(a) - rank(b));
  const h = good[0];
  return { start: h.start, end: h.end, exact: h.score === 1 };

  function rank(x: Hit) {
    // prefer before the caret, nearest first; then after the caret
    return x.end <= caret ? caret - x.end : 1e6 + (x.start - caret);
  }
}

export type CaseStyle = 'camel' | 'pascal' | 'snake' | 'kebab' | 'constant' | 'lower' | 'upper' | 'title' | 'other';

export function detectStyle(s: string): CaseStyle {
  if (/^[a-z][a-z0-9]*(?:[A-Z][a-z0-9]*)+$/.test(s)) return 'camel';
  if (/^(?:[A-Z][a-z0-9]+){2,}$/.test(s)) return 'pascal';
  if (/^[a-z0-9]+(?:_[a-z0-9]+)+$/.test(s)) return 'snake';
  if (/^[a-z0-9]+(?:-[a-z0-9]+)+$/.test(s)) return 'kebab';
  if (/^[A-Z0-9]+(?:_[A-Z0-9]+)+$/.test(s)) return 'constant';
  if (/^[a-z]+$/.test(s)) return 'lower';
  if (/^[A-Z]{2,}$/.test(s)) return 'upper';
  if (/^[A-Z][a-z]+$/.test(s)) return 'title';
  return 'other';
}

/** Re-case spoken words to match the identifier they replace ("use reducer" → useReducer). */
export function applyStyle(words: string[], style: CaseStyle): string {
  const parts = words.flatMap((w) => splitIdentifier(w).filter((p) => !p.symbol).map((p) => p.text));
  if (!parts.length) return words.join(' ');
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
    default:
      return words.join(' ');
  }
}

/** Expand a hit to cover whole words when it lines up with word boundaries. */
export function wordAt(doc: string, pos: number): { start: number; end: number } {
  let s = pos;
  let e = pos;
  while (s > 0 && !/\s/.test(doc[s - 1])) s--;
  while (e < doc.length && !/\s/.test(doc[e])) e++;
  // trim punctuation
  while (s < e && /[("'“‘\[{]/.test(doc[s])) s++;
  while (e > s && /[)"'”’\]}.,;:!?]/.test(doc[e - 1])) e--;
  return { start: s, end: e };
}

export const normWords = (words: string[]) => words.map(norm).filter(Boolean);
