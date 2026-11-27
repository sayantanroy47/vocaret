import type { Word } from '../types';

/**
 * Working token used by the pipeline stages. Surface text is split into
 * leading punctuation, the core word and trailing punctuation so stages can
 * reason about words without losing formatting.
 */
export interface Tok {
  lead: string;
  core: string;
  trail: string;
  confidence: number;
  alternatives: string[];
  start?: number;
  end?: number;
  /** Set when a stage rewrote this token. */
  tag?: {
    kind: 'vocab' | 'repair';
    original: string;
    alternatives: string[];
    confidence: number;
    /** Number of tokens (starting here) the tag covers. Default 1. */
    span?: number;
  };
}

const LEAD_RE = /^[("'“‘\[{¿¡]+/;
const TRAIL_RE = /[)"'”’\]}.,;:!?…]+$/;

export function splitSurface(text: string): { lead: string; core: string; trail: string } {
  let core = text;
  const lead = core.match(LEAD_RE)?.[0] ?? '';
  core = core.slice(lead.length);
  let trail = core.match(TRAIL_RE)?.[0] ?? '';
  // Keep a dot that belongs to the word ("e.g.", "v1.2", "useState.ts") but strip sentence dots.
  if (trail && trail.length < core.length) {
    core = core.slice(0, core.length - trail.length);
  } else if (trail) {
    // token is only punctuation
    core = '';
    trail = text.slice(lead.length);
  }
  return { lead, core, trail };
}

export function toToks(words: Word[]): Tok[] {
  const out: Tok[] = [];
  for (const w of words) {
    // Engines sometimes return multi-word "words"; split them, sharing confidence.
    const parts = w.text.trim().split(/\s+/).filter(Boolean);
    for (const p of parts) {
      const s = splitSurface(p);
      if (!s.core && out.length) {
        // bare punctuation attaches to the previous token
        out[out.length - 1].trail += s.lead + s.trail;
        continue;
      }
      out.push({
        ...s,
        confidence: clamp01(w.confidence ?? 1),
        alternatives: parts.length === 1 ? [...(w.alternatives ?? [])] : [],
        start: w.start,
        end: w.end,
      });
    }
  }
  return out;
}

export const surface = (t: Tok) => t.lead + t.core + t.trail;
export const toksToText = (toks: Tok[]) => toks.map(surface).join(' ');

/** Lowercased letters/digits only. */
export function norm(s: string): string {
  return s.toLowerCase().normalize('NFKD').replace(/[̀-ͯ]/g, '').replace(/[^\p{L}\p{N}]+/gu, '');
}

export const endsSentence = (t: Tok | undefined) => !!t && /[.!?…]/.test(t.trail);

export function clamp01(n: number): number {
  return Number.isFinite(n) ? Math.min(1, Math.max(0, n)) : 1;
}

export function capitalize(s: string): string {
  return s.replace(/^(\P{L}*)(\p{L})/u, (_m, a: string, b: string) => a + b.toUpperCase());
}

export function decapitalize(s: string): string {
  return s.replace(/^(\P{L}*)(\p{L})/u, (_m, a: string, b: string) => a + b.toLowerCase());
}

/**
 * Parse simulated transcripts: `word~0.4` sets confidence,
 * `word~0.4[alt one|alt two]` adds alternatives. Used by demos/tests and
 * by hosts that receive plain text from another recogniser.
 */
export function wordsFromMarkup(text: string): Word[] {
  const words: Word[] = [];
  // word, optional ~confidence, optional [alt|alt], then any trailing punctuation
  const re = /([^\s~[]+)(?:~(\d*\.?\d+))?(?:\[([^\]]*)\])?(\S*)/g;
  let m: RegExpExecArray | null;
  while ((m = re.exec(text))) {
    const [, w, c, alts, trail] = m;
    words.push({
      text: w + trail,
      confidence: c !== undefined ? Number(c) : 1,
      alternatives: alts ? alts.split('|').map((a) => a.trim()).filter(Boolean) : undefined,
    });
  }
  return words;
}

/** Function words: used to find where a spoken repair's "head" ends, and as anchors. */
export const FUNCTION_WORDS = new Set(
  'a an the and or but so to of in on at for with from by as into onto over under about after before than then that this these those is are was were be been it its we you they i he she our your their my me us them if when while because which who whom whose'.split(
    ' ',
  ),
);

/** Very common words that ASR capitalises only because they start an utterance. */
export const COMMON_WORDS = new Set(
  [
    ...FUNCTION_WORDS,
    ...'also let lets let\'s can could should would will just maybe please now okay ok yes no not do does did have has had make makes made use used using add update fix change move check run send ask tell write read see look need want think try keep put set get go going there here what why how where all some any each every more most other new old first last next same such only very well really actually still again too even'.split(
      ' ',
    ),
  ].map((w) => w.toLowerCase()),
);

/** Plain text → words with uniform confidence (no markup parsing). */
export function wordsFromText(text: string, confidence = 1): Word[] {
  return text
    .trim()
    .split(/\s+/)
    .filter(Boolean)
    .map((t) => ({ text: t, confidence }));
}
