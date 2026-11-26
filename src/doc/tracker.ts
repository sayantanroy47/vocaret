import type { Span, SpanKind } from '../types';

/** A span placed in the live draft. */
export interface LiveSpan extends Span {
  id: number;
  /** The exact text it should cover; if the draft no longer matches, it is dropped. */
  expect: string;
}

/** Something Parlance did that "scratch that" can undo. */
export interface HistoryEntry {
  id: number;
  start: number;
  end: number;
  /** Text that [start, end) replaced. Empty for plain insertions. */
  before: string;
  label: string;
  kind: 'insert' | 'edit';
}

export interface Edit {
  start: number;
  /** length removed from the old text */
  removed: number;
  /** length inserted */
  inserted: number;
}

/** Single contiguous edit explaining old → new (common prefix/suffix). */
export function diffEdit(oldText: string, newText: string): Edit | null {
  if (oldText === newText) return null;
  let p = 0;
  const max = Math.min(oldText.length, newText.length);
  while (p < max && oldText.charCodeAt(p) === newText.charCodeAt(p)) p++;
  let s = 0;
  while (
    s < max - p &&
    oldText.charCodeAt(oldText.length - 1 - s) === newText.charCodeAt(newText.length - 1 - s)
  )
    s++;
  return { start: p, removed: oldText.length - p - s, inserted: newText.length - p - s };
}

let nextId = 1;

/**
 * Keeps annotation spans and undo history aligned with a draft that the
 * user keeps editing. Spans the user types into are dropped (they have
 * taken ownership of those words); history entries stretch to absorb edits
 * made inside them.
 */
export class DraftTracker {
  spans: LiveSpan[] = [];
  history: HistoryEntry[] = [];
  text = '';

  constructor(text = '') {
    this.text = text;
  }

  addSpans(base: number, spans: Span[], text: string) {
    for (const s of spans) {
      const start = base + s.start;
      const end = base + s.end;
      this.spans.push({ ...s, start, end, id: nextId++, expect: text.slice(start, end) });
    }
    this.spans.sort((a, b) => a.start - b.start);
  }

  pushHistory(e: Omit<HistoryEntry, 'id'>) {
    this.history.push({ ...e, id: nextId++ });
    if (this.history.length > 50) this.history.shift();
  }

  /** Apply a known edit (preferred: exact) and move the text forward. */
  apply(edit: Edit, newText: string) {
    const end = edit.start + edit.removed;
    const delta = edit.inserted - edit.removed;
    this.spans = this.spans.filter((s) => {
      if (s.end <= edit.start && !(edit.removed === 0 && s.end === edit.start && edit.inserted > 0 && isWordChar(newText[edit.start]))) return true;
      if (s.start >= end) {
        if (edit.removed === 0 && s.start === edit.start && isWordChar(newText[edit.start + edit.inserted - 1])) return false;
        s.start += delta;
        s.end += delta;
        return true;
      }
      return false; // edited inside: user owns it now
    });
    this.spans = this.spans.filter((s) => newText.slice(s.start, s.end) === s.expect);

    this.history = this.history.filter((h) => {
      if (h.end < edit.start) return true;
      if (h.start > end) {
        h.start += delta;
        h.end += delta;
        return true;
      }
      if (edit.start >= h.start && end <= h.end) {
        h.end += delta;
        return true;
      }
      return false;
    });
    this.text = newText;
  }

  /** Reconcile with a text we did not author (user typing, host reset). */
  sync(newText: string) {
    const e = diffEdit(this.text, newText);
    if (e) this.apply(e, newText);
  }

  spanAt(pos: number): LiveSpan | undefined {
    return this.spans.find((s) => pos >= s.start && pos <= s.end);
  }

  removeSpan(id: number) {
    this.spans = this.spans.filter((s) => s.id !== id);
  }

  clear() {
    this.spans = [];
    this.history = [];
  }

  byKind(kind: SpanKind) {
    return this.spans.filter((s) => s.kind === kind);
  }
}

function isWordChar(c: string | undefined) {
  return !!c && /[\p{L}\p{N}_]/u.test(c);
}
