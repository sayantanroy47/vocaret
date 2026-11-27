import type { VocabEntry, VocabKind, VocabSource } from '../types';
import { phoneticKey } from '../text/phonetic';
import { similarity } from '../text/similarity';
import { FUNCTION_WORDS, norm, surface, type Tok } from '../text/tokens';
import { spokenForms } from './spoken';

export interface CompiledForm {
  tokens: string[];
  joined: string;
  phon: string;
  /** Contains a spoken symbol ("dot", "slash", "at"), so it can't be ordinary prose. */
  explicit: boolean;
  /** Spoken symbol words ("dot", "at") that must be heard for this form to match. */
  symbols: string[];
}

export interface CompiledEntry {
  term: string;
  kind?: VocabKind;
  weight: number;
  forms: CompiledForm[];
}

export interface Vocabulary {
  entries: CompiledEntry[];
  /** Canonical terms by weight, for engine-side prompting. */
  hints: string[];
}

export function resolveVocab(src: VocabSource | undefined): VocabEntry[] {
  if (!src) return [];
  return typeof src === 'function' ? src() : src;
}

export function compileVocab(entries: VocabEntry[]): Vocabulary {
  const seen = new Set<string>();
  const out: CompiledEntry[] = [];
  for (const raw of entries) {
    const e = typeof raw === 'string' ? { term: raw } : raw;
    const term = e.term?.trim();
    if (!term || seen.has(term)) continue;
    seen.add(term);
    const forms: CompiledForm[] = [];
    const push = (tokens: string[], explicit: boolean, symbols: string[]) => {
      const joined = tokens.join('');
      if (!joined || forms.some((f) => f.joined === joined && f.explicit === explicit)) return;
      forms.push({ tokens, joined, phon: phoneticKey(joined), explicit, symbols });
    };
    for (const f of spokenForms(term, e.kind)) push(f.tokens, f.explicit, f.symbols);
    for (const s of e.spoken ?? []) {
      const toks = s.toLowerCase().split(/\s+/).map(norm).filter(Boolean);
      // A hand-written spoken form is deliberate, so treat it as explicit.
      push(toks, true, []);
    }
    out.push({ term, kind: e.kind, weight: e.weight ?? 1, forms });
  }
  const hints = [...out].sort((a, b) => b.weight - a.weight).map((e) => e.term);
  return { entries: out, hints };
}

export interface VocabOptions {
  /** Base similarity needed for a fuzzy rewrite. Default 0.8. */
  threshold?: number;
  /**
   * Words the engine is at least this sure of are only rewritten on very
   * strong matches. Default 0.85.
   */
  confidenceGate?: number;
}

interface Candidate {
  i: number;
  w: number;
  entry: CompiledEntry;
  score: number;
}

/**
 * Rewrite spans of tokens that sound like vocabulary terms.
 *
 * Acoustic confidence and the context prior trade off: the less sure the
 * engine was about a word, the weaker the vocabulary match needs to be to
 * replace it. Exact spoken forms made of ordinary words ("use state") are
 * left alone unless the engine itself hesitated, so prose like "I use state
 * machines" survives.
 */
export function applyVocab(toks: Tok[], vocab: Vocabulary, opts: VocabOptions = {}): Tok[] {
  if (!vocab.entries.length || !toks.length) return toks;
  const T = opts.threshold ?? 0.8;
  const gate = opts.confidenceGate ?? 0.85;
  const n = toks.length;
  const norms = toks.map((t) => norm(t.core));
  const cands: Candidate[] = [];

  for (let i = 0; i < n; i++) {
    if (!norms[i] || toks[i].tag) continue;
    for (const entry of vocab.entries) {
      for (let fi = 0; fi < entry.forms.length; fi++) {
        const form = entry.forms[fi];
        const L = form.tokens.length;
        for (let w = Math.max(1, L - 1); w <= L + 1 && i + w <= n; w++) {
          // never merge across punctuation or already-rewritten tokens
          let ok = true;
          let minConf = 1;
          let joined = '';
          for (let k = i; k < i + w; k++) {
            if (toks[k].tag || (k < i + w - 1 && toks[k].trail) || (k > i && toks[k].lead)) {
              ok = false;
              break;
            }
            minConf = Math.min(minConf, toks[k].confidence);
            joined += norms[k];
          }
          if (!ok || !joined) continue;
          if (form.symbols.length && !symbolsHeard(form, toks, norms, i, w)) continue;
          // A window may not start/end on a function word the form doesn't contain
          // ("I use state" must not swallow the "I").
          if (w > 1 && FUNCTION_WORDS.has(norms[i]) && norms[i] !== form.tokens[0]) continue;
          if (w > 1 && FUNCTION_WORDS.has(norms[i + w - 1]) && norms[i + w - 1] !== form.tokens[L - 1]) continue;

          const ratio = joined.length / form.joined.length;
          if (ratio < 0.6 || ratio > 1.6) continue;
          const exact = joined === form.joined;
          if (!exact && form.joined.length < 4) continue;

          const charSim = exact ? 1 : similarity(joined, form.joined);
          const phonSim = form.phon.length >= 2 ? similarity(phoneticKey(joined), form.phon) : charSim;
          const score = Math.max(charSim, (charSim + phonSim) / 2);

          // Lower the bar as acoustic confidence drops.
          const doubt = Math.min(1, Math.max(0, (gate - minConf) / gate));
          const effT = T - 0.2 * doubt;
          const unsure = minConf < gate;

          // Already exactly the term: nothing to do.
          const windowText = toks.slice(i, i + w).map((t) => t.core).join(' ');
          if (windowText === entry.term) continue;

          let accept = false;
          if (form.explicit) accept = score >= effT;
          else if (exact) accept = unsure || entry.weight >= 2 || isCasingOnly(windowText, entry.term);
          else
            accept =
              (score >= effT && (unsure || (score >= 0.92 && charSim >= 0.9))) ||
              // An unknown word split into ordinary ones that sound exactly like a
              // term ("post grace" → Postgres, "cube cuddle" → kubectl): accents
              // and missing vocabulary do this even when the engine is confident.
              (w >= 2 && phonSim === 1 && charSim >= 0.6 && form.joined.length >= 5 && form.phon.length >= 3);

          // Reduced forms (no extension, no separators) rank below a full match of another term.
          const bonus = 0.01 * Math.log2(1 + entry.weight) + 0.001 * w - (fi > 0 ? 0.02 : 0);
          if (accept) cands.push({ i, w, entry, score: score + bonus });
        }
      }
    }
  }

  if (!cands.length) return toks;
  cands.sort((a, b) => b.score - a.score);
  const taken = new Array<boolean>(n).fill(false);
  const chosen: Candidate[] = [];
  for (const c of cands) {
    let free = true;
    for (let k = c.i; k < c.i + c.w; k++) if (taken[k]) free = false;
    if (!free) continue;
    for (let k = c.i; k < c.i + c.w; k++) taken[k] = true;
    chosen.push(c);
  }
  chosen.sort((a, b) => a.i - b.i);

  const out: Tok[] = [];
  let k = 0;
  for (const c of chosen) {
    while (k < c.i) out.push(toks[k++]);
    const win = toks.slice(c.i, c.i + c.w);
    const original = win.map((t) => t.core).join(' ');
    const first = win[0];
    const last = win[win.length - 1];
    const conf = Math.min(1, c.score);
    out.push({
      lead: first.lead,
      core: c.entry.term,
      trail: last.trail,
      confidence: conf,
      alternatives: [],
      start: first.start,
      end: last.end,
      tag: { kind: 'vocab', original, alternatives: [original], confidence: conf },
    });
    k = c.i + c.w;
  }
  while (k < n) out.push(toks[k++]);
  return out;
}

const SYMBOL_CHARS: Record<string, string> = { dot: '.', slash: '/', backslash: String.fromCharCode(92), at: '@', hash: '#', colon: ':', plus: '+', tilde: '~', and: '&', dollar: '$', star: '*' };

/** An explicit form only matches if its symbols were actually said or written. */
function symbolsHeard(form: CompiledForm, toks: Tok[], norms: string[], i: number, w: number): boolean {
  const words = norms.slice(i, i + w);
  const raw = toks.slice(i, i + w).map((t) => t.lead + t.core).join(' ');
  return form.symbols.every((s) => words.includes(s) || (s in SYMBOL_CHARS && raw.includes(SYMBOL_CHARS[s])));
}

/** "postgres" → "Postgres": safe to apply even when the engine was confident. */
function isCasingOnly(heard: string, term: string): boolean {
  return heard.toLowerCase() === term.toLowerCase() && /[A-Z]/.test(term) && !/\s/.test(term) && term.length > 3;
}

export function describe(toks: Tok[]): string {
  return toks.map(surface).join(' ');
}
