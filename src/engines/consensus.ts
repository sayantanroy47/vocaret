import type { Word } from '../types';
import { norm } from '../text/tokens';

/**
 * Turn an n-best list of whole-utterance hypotheses into per-word
 * confidence and alternatives by aligning them word-by-word. Where the
 * hypotheses disagree, the word is uncertain and the other readings become
 * its alternatives. Works for any engine that only returns phrase-level
 * n-best (Web Speech API, many cloud APIs).
 */
export function alignHypotheses(hyps: { text: string; confidence?: number }[]): Word[] {
  const best = hyps[0];
  if (!best) return [];
  const bw = best.text.trim().split(/\s+/).filter(Boolean);
  const base = clamp(best.confidence ?? 0.9);
  const alts: Set<string>[] = bw.map(() => new Set());
  const disagree = bw.map(() => 0);

  for (const h of hyps.slice(1)) {
    const hw = h.text.trim().split(/\s+/).filter(Boolean);
    for (const [i, j] of align(bw.map(norm), hw.map(norm))) {
      if (i < 0) continue;
      if (j < 0) {
        disagree[i]++;
        continue;
      }
      if (norm(bw[i]) !== norm(hw[j])) {
        alts[i].add(hw[j]);
        disagree[i]++;
      }
    }
  }
  const others = Math.max(1, hyps.length - 1);
  return bw.map((text, i) => ({
    text,
    confidence: disagree[i] ? Math.min(base, 0.65 - 0.25 * (disagree[i] / others)) : base,
    alternatives: [...alts[i]],
  }));
}

/** Levenshtein alignment; returns index pairs (-1 = gap). */
export function align(a: string[], b: string[]): [number, number][] {
  const n = a.length;
  const m = b.length;
  const d: number[][] = Array.from({ length: n + 1 }, (_, i) => Array.from({ length: m + 1 }, (_, j) => (i === 0 ? j : j === 0 ? i : 0)));
  for (let i = 1; i <= n; i++)
    for (let j = 1; j <= m; j++) d[i][j] = Math.min(d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1));
  const out: [number, number][] = [];
  let i = n;
  let j = m;
  while (i > 0 || j > 0) {
    if (i > 0 && j > 0 && d[i][j] === d[i - 1][j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1)) out.push([--i, --j]);
    else if (i > 0 && d[i][j] === d[i - 1][j] + 1) out.push([--i, -1]);
    else out.push([-1, --j]);
  }
  return out.reverse();
}

const clamp = (n: number) => (Number.isFinite(n) && n > 0 ? Math.min(1, n) : 0.9);
