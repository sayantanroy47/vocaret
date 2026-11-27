import type { Action, Plan, Span, TraceStep, Word } from '../types';
import { surface, toksToText, toToks, type Tok } from '../text/tokens';
import { applyRepairs, collapseRepeats, dropFillers, type CleanupOptions, type RepairNote } from './cleanup';
import { parseCommands, type CommandOptions } from './commands';
import { applySymbols } from './symbols';
import { applyVocab, compileVocab, type VocabOptions, type Vocabulary } from './vocab';

export interface PipelineOptions {
  vocabulary?: Vocabulary;
  vocab?: VocabOptions;
  cleanup?: CleanupOptions | false;
  commands?: CommandOptions;
  /** Spoken symbols to characters ("src slash app dot tsx" → src/app.tsx, "dash dash watch" → --watch). Default true. */
  symbols?: boolean;
  /** Words below this confidence get an "uncertain" underline. Default 0.6. */
  underlineBelow?: number;
}

const EMPTY_VOCAB = compileVocab([]);

/**
 * Words in, actions out. Pure and synchronous: easy to unit test and to run
 * anywhere (main thread, worker, server).
 *
 *   engine words → fillers/stutters → vocabulary → spoken symbols → self-repairs → commands → actions
 */
export function processUtterance(words: Word[], opts: PipelineOptions = {}): Plan {
  const trace: TraceStep[] = [];
  let toks = toToks(words);
  trace.push({ stage: 'engine', text: toksToText(toks) });
  if (!toks.length) return { actions: [], trace };

  const cleanup = opts.cleanup === false ? null : { fillers: 'safe' as const, repetitions: true, repairs: true, ...opts.cleanup };

  if (cleanup) {
    const before = toksToText(toks);
    if (cleanup.fillers) toks = dropFillers(toks, cleanup.fillers);
    if (cleanup.repetitions) toks = collapseRepeats(toks);
    const after = toksToText(toks);
    if (after !== before) trace.push({ stage: 'cleanup', text: after });
  }

  const vocab = opts.vocabulary ?? EMPTY_VOCAB;
  {
    const next = applyVocab(toks, vocab, opts.vocab);
    if (next !== toks) {
      const changes = next.filter((t) => t.tag?.kind === 'vocab').map((t) => `${t.tag!.original} → ${t.core}`);
      trace.push({ stage: 'vocab', text: toksToText(next), detail: changes.join(', ') });
    }
    toks = next;
  }

  if (opts.symbols !== false) {
    const next = applySymbols(toks);
    const text = toksToText(next);
    if (text !== toksToText(toks)) trace.push({ stage: 'symbols', text });
    toks = next;
  }

  if (cleanup?.repairs) {
    const notes: RepairNote[] = [];
    toks = applyRepairs(toks, notes);
    if (notes.length)
      trace.push({ stage: 'repair', text: toksToText(toks), detail: notes.map((n) => `${n.removed} → ${n.replacement}`).join(', ') });
  }

  const segs = parseCommands(toks, opts.commands);
  const actions: Action[] = [];
  for (const s of segs) {
    if (s.kind === 'command') {
      actions.push(s.action);
      trace.push({ stage: 'command', text: s.said, detail: s.action.type });
    } else if (s.toks.length) {
      actions.push(buildInsert(s.toks, opts.underlineBelow ?? 0.6));
    }
  }
  return { actions, trace };
}

/** Render tokens to text and compute annotation spans over it. */
export function buildInsert(toks: Tok[], underlineBelow: number): Extract<Action, { type: 'insert' }> {
  let text = '';
  const starts: number[] = [];
  const ends: number[] = [];
  toks.forEach((t, i) => {
    if (i) text += ' ';
    starts.push(text.length + t.lead.length);
    text += surface(t);
    ends.push(text.length - t.trail.length);
  });

  const spans: Span[] = [];
  for (let i = 0; i < toks.length; i++) {
    const t = toks[i];
    if (t.tag) {
      const n = Math.max(1, Math.min(t.tag.span ?? 1, toks.length - i));
      spans.push({
        start: starts[i],
        end: ends[i + n - 1],
        kind: t.tag.kind,
        confidence: t.tag.confidence,
        alternatives: dedupe(t.tag.alternatives, text.slice(starts[i], ends[i + n - 1])),
        original: t.tag.original,
      });
      i += n - 1;
    } else if (t.confidence < underlineBelow && t.core) {
      spans.push({
        start: starts[i],
        end: ends[i],
        kind: 'uncertain',
        confidence: t.confidence,
        alternatives: dedupe(t.alternatives, t.core),
      });
    }
  }
  return { type: 'insert', text, spans };
}

function dedupe(list: string[], current: string): string[] {
  const seen = new Set([current.toLowerCase()]);
  const out: string[] = [];
  for (const a of list) {
    const k = a.trim().toLowerCase();
    if (!k || seen.has(k)) continue;
    seen.add(k);
    out.push(a.trim());
  }
  return out;
}

export { compileVocab, applyVocab } from './vocab';
export type { Vocabulary, VocabOptions } from './vocab';
export type { CleanupOptions } from './cleanup';
export type { CommandOptions } from './commands';
