import { applyStyle, detectStyle, diffEdit, findSpoken, listify, suggestTerms, wholeWords, type Edit } from './text';

/* ------------------------------------------------------------------ */
/*  Engine events (as parlance-cli stream / the C API report them)     */
/* ------------------------------------------------------------------ */

export const WORD_VOCABULARY = 1;
export const WORD_UNCERTAIN = 2;
export const WORD_REMOVED = 4;

export const JOIN_REPLACE = 4;

/** `parlance_event.command` (PARLANCE_COMMAND_*). */
export const Command = {
  NewLine: 1,
  NewParagraph: 2,
  Undo: 3,
  Replace: 4,
  Delete: 5,
  DeleteLastWord: 6,
  DeleteLastSentence: 7,
  BulletList: 8,
  NumberedList: 9,
  Send: 10,
  Clear: 11,
} as const;

export interface EngineWord {
  text: string;
  confidence: number;
  flags: number;
  /** What was heard where a stage rewrote the word. */
  original?: string;
  start_ms?: number;
  end_ms?: number;
}

/** The fields of an engine event the composer reads (snake_case, as the CLI prints them). */
export interface EngineEvent {
  kind: string;
  text?: string;
  transcript?: string;
  join?: number;
  command?: number;
  command_target?: string;
  command_replacement?: string;
  command_said?: string;
  words?: EngineWord[];
}

/* ------------------------------------------------------------------ */
/*  Spans                                                              */
/* ------------------------------------------------------------------ */

/**
 * - `uncertain`: the engine was unsure of the word.
 * - `corrected`: a stage rewrote it (vocabulary, spoken symbols, a
 *   self-correction); `alternatives[0]` is what was heard.
 */
export type SpanKind = 'uncertain' | 'corrected';

export interface Span {
  id: number;
  start: number;
  end: number;
  kind: SpanKind;
  /** The text it covers; if the draft no longer has it there, the span is dropped. */
  text: string;
  /** One-click replacements, best first. */
  alternatives: string[];
  confidence: number;
}

/** What `handle()` did, for the host's status line and its send button. */
export interface Effect {
  /** "Send it": the host submits the draft. */
  send?: boolean;
  /** A command that was applied (or fell back to dictation). */
  command?: { kind: number; applied: boolean; label: string };
}

export interface DraftOptions {
  /** Terms the harness knows; uncertain words get the sound-alikes as suggestions. */
  vocabulary?: () => readonly string[];
}

interface Snapshot {
  value: string;
  caret: number;
}

interface Take {
  /** Where this take's text began (for "make that a list"). */
  origin: number;
  /** The live region: the part of the transcript not yet committed. */
  start: number;
  len: number;
  /** Transcript text already committed to the draft (before a command). */
  consumed: string;
  /** The transcript last rendered. */
  last: string;
  /** Draft after the last FINAL: what "scratch that" goes back to. */
  afterFinal: Snapshot;
}

let nextSpanId = 1;

/**
 * The draft and what dictation does to it, without a DOM: the text, the
 * caret, the live take, voice commands, undo, and annotation spans. The
 * `Composer` binds one to a textarea; tests drive it directly.
 *
 * A take runs from the mic turning on to FINISHED. Its text sits at the caret
 * position the take started at; every PARTIAL and FINAL carries the take's
 * whole running transcript, so the region is re-rendered from it (this also
 * applies a correction that replaced an earlier utterance). A voice command
 * commits the region and edits the draft; later text continues after it.
 */
export class Draft {
  value = '';
  caret = 0;
  spans: Span[] = [];
  private undoStack: Snapshot[] = [];
  private take: Take | null = null;
  private readonly opts: DraftOptions;

  constructor(value = '', opts: DraftOptions = {}) {
    this.value = value;
    this.caret = value.length;
    this.opts = opts;
  }

  get takeActive(): boolean {
    return !!this.take;
  }

  /* ---------------------------- editing ---------------------------- */

  /** Any change to the text (the user typing, or the host setting it). Keeps spans and the take aligned. */
  setText(value: string, caret = value.length): void {
    const e = diffEdit(this.value, value);
    this.value = value;
    this.caret = Math.max(0, Math.min(caret, value.length));
    if (!e) return;
    this.shift(e, value.slice(e.start, e.start + e.inserted));
    const t = this.take;
    if (t) {
      const end = e.start + e.removed;
      if (end <= t.start) t.start += e.inserted - e.removed;
      else if (e.start < t.start + t.len || t.start > value.length) {
        // The host or the user edited the live text: keep what is there and
        // continue after the edit.
        t.consumed = t.last;
        t.start = Math.min(e.start + e.inserted, value.length);
        t.len = 0;
      }
    }
  }

  /** Replace [start, end) with `text`; the caret goes after it. */
  replace(start: number, end: number, text: string): void {
    const value = this.value.slice(0, start) + text + this.value.slice(end);
    this.value = value;
    this.caret = start + text.length;
    this.shift({ start, removed: end - start, inserted: text.length }, text);
  }

  /** Replace [start, end) with `text` through the smallest edit, so spans outside the change survive. */
  private patch(start: number, end: number, text: string): void {
    const e = diffEdit(this.value.slice(start, end), text);
    if (!e) return;
    this.replace(start + e.start, start + e.start + e.removed, text.slice(e.start, e.start + e.inserted));
  }

  private shift(e: Edit, inserted: string) {
    const end = e.start + e.removed;
    const d = e.inserted - e.removed;
    // Letters typed against a word's edge edit that word.
    const glueRight = /^[\p{L}\p{N}]/u.test(inserted);
    const glueLeft = /[\p{L}\p{N}]$/u.test(inserted);
    this.spans = this.spans.filter(
      (s) => (s.end < e.start || (s.end === e.start && !glueRight)) || (s.start > end || (s.start === end && !glueLeft)),
    );
    for (const s of this.spans) if (s.start >= end) (s.start += d), (s.end += d);
    const t = this.take;
    if (t) {
      if (t.origin >= end) t.origin += d;
      else if (t.origin > e.start) t.origin = e.start;
    }
  }

  /** Spans whose text is still where they say. */
  liveSpans(): Span[] {
    this.spans = this.spans.filter((s) => this.value.slice(s.start, s.end) === s.text);
    return this.spans;
  }

  /** Swap a span's text for an alternative; the old text becomes the alternative. */
  choose(spanId: number, alt: string): void {
    const s = this.spans.find((x) => x.id === spanId);
    if (!s || this.value.slice(s.start, s.end) !== s.text) return;
    this.pushUndo();
    const old = s.text;
    const start = s.start;
    this.replace(s.start, s.end, alt);
    this.spans.push({ id: nextSpanId++, start, end: start + alt.length, kind: 'corrected', text: alt, alternatives: [old], confidence: 1 });
  }

  dismiss(spanId: number): void {
    this.spans = this.spans.filter((s) => s.id !== spanId);
  }

  /* ----------------------------- takes ----------------------------- */

  /** The mic turned on: the take's text goes at the caret (replacing a selection). */
  startTake(selectionEnd = this.caret): void {
    // Taken before the selection goes, so "scratch that" brings it back.
    const before = this.snapshot();
    if (selectionEnd > this.caret) this.replace(this.caret, selectionEnd, '');
    this.take = { origin: this.caret, start: this.caret, len: 0, consumed: '', last: '', afterFinal: before };
  }

  /** Handle one engine event; returns what the host should do. */
  handle(ev: EngineEvent): Effect {
    if (ev.kind === 'finished' || ev.kind === 'cancelled') {
      this.take = null;
      return {};
    }
    if (ev.kind !== 'partial' && ev.kind !== 'final') return {};
    if (!this.take) this.startTake();
    const t = this.take!;
    this.render(ev.transcript ?? ev.text ?? '');
    if (ev.kind !== 'final') return {};

    if (ev.text) {
      this.undoStack.push(t.afterFinal);
      this.addSpans(ev);
    }
    t.afterFinal = this.snapshot();
    if (!ev.command) return {};

    // Commit the take's text so far, then edit the draft.
    t.consumed = ev.transcript ?? t.consumed;
    t.start += t.len;
    t.len = 0;
    const effect = this.command(ev);
    if (this.take) {
      this.take.start = this.caret;
      this.take.len = 0;
      this.take.afterFinal = this.snapshot();
    }
    return effect;
  }

  /** The draft text of the current take so far. */
  takeText(): string {
    return this.take ? this.value.slice(this.take.origin, this.take.start + this.take.len) : '';
  }

  private snapshot(): Snapshot {
    return { value: this.value, caret: this.caret };
  }

  private pushUndo() {
    this.undoStack.push(this.snapshot());
    if (this.undoStack.length > 50) this.undoStack.shift();
  }

  /** Re-render the live region from the running transcript. */
  private render(transcript: string) {
    const t = this.take!;
    t.last = transcript;
    let rest = transcript;
    if (t.consumed) {
      if (transcript.startsWith(t.consumed)) rest = transcript.slice(t.consumed.length);
      else {
        // The engine adjusted the committed part. Its last punctuation: keep
        // what follows the change. Anything earlier (a capital, say): the
        // committed part is as long as before, so keep what follows it.
        let p = 0;
        while (p < transcript.length && p < t.consumed.length && transcript[p] === t.consumed[p]) p++;
        rest = transcript.slice(p >= t.consumed.length - 2 ? p : t.consumed.length);
        rest = rest.replace(/^[.,;:!?]+/, '');
      }
    }
    rest = rest.replace(/^\s+/, '');
    const before = this.value[t.start - 1];
    const after = this.value[t.start + t.len];
    const lead = rest && before && !/\s/.test(before) && !/^[.,;:!?)\]]/.test(rest) ? ' ' : '';
    const trail = rest && after && /[\p{L}\p{N}]/u.test(after) ? ' ' : '';
    const text = lead + rest + trail;
    this.patch(t.start, t.start + t.len, text);
    t.len = text.length;
    this.caret = t.start + t.len - trail.length;
  }

  /** Underline what the engine was unsure of or rewrote, in the text just rendered. */
  private addSpans(ev: EngineEvent) {
    const t = this.take!;
    const region = this.value.slice(t.start, t.start + t.len);
    const text = ev.text ?? '';
    let base = region.lastIndexOf(text);
    if (base < 0 || !text) return;
    base += t.start;
    const vocab = this.opts.vocabulary?.() ?? [];
    let pos = 0;
    for (const w of ev.words ?? []) {
      if (w.flags & WORD_REMOVED) continue;
      const at = text.indexOf(w.text, pos);
      if (at < 0) continue;
      pos = at + w.text.length;
      // The word itself, without punctuation around it.
      const m = /^([("'\[“‘]*)(.*?)([)"'\]”’.,;:!?…]*)$/su.exec(w.text)!;
      const core = m[2];
      if (!core) continue;
      const start = base + at + m[1].length;
      const end = start + core.length;
      if (w.original) {
        const heard = w.original.replace(/[.,;:!?]+$/, '');
        if (heard && heard !== core)
          this.spans.push({ id: nextSpanId++, start, end, kind: 'corrected', text: core, alternatives: [heard], confidence: w.confidence });
      } else if (w.flags & WORD_UNCERTAIN) {
        this.spans.push({
          id: nextSpanId++,
          start,
          end,
          kind: 'uncertain',
          text: core,
          alternatives: suggestTerms(core, vocab),
          confidence: w.confidence,
        });
      }
    }
  }

  /* --------------------------- commands ---------------------------- */

  private command(ev: EngineEvent): Effect {
    const kind = ev.command!;
    const said = ev.command_said ?? '';
    const done = (applied: boolean, label: string): Effect => ({ command: { kind, applied, label } });
    // Dictate the sentence when a command has nothing to act on.
    const dictate = (label: string) => {
      this.insertAtCaret(said);
      return done(false, label);
    };

    switch (kind) {
      case Command.NewLine:
      case Command.NewParagraph: {
        this.pushUndo();
        // Spaces on both sides go: mid-text, the take leaves one after the caret.
        let s = this.caret;
        while (s > 0 && this.value[s - 1] === ' ') s--;
        let e = this.caret;
        while (e < this.value.length && this.value[e] === ' ') e++;
        this.replace(s, e, kind === Command.NewLine ? '\n' : '\n\n');
        return done(true, kind === Command.NewLine ? 'New line' : 'New paragraph');
      }
      case Command.Undo: {
        const s = this.undoStack.pop();
        if (!s) return done(false, 'Nothing to undo');
        this.setText(s.value, s.caret);
        return done(true, 'Undone');
      }
      case Command.Replace: {
        const target = ev.command_target ?? '';
        const repl = ev.command_replacement ?? '';
        const hit = findSpoken(this.value, target, this.caret);
        if (!hit || !repl) return dictate(`“${target}” is not in the draft`);
        const word = wholeWords(this.value, hit.start, hit.end);
        const whole = word.start === hit.start && word.end === hit.end;
        const found = this.value.slice(hit.start, hit.end);
        const style = detectStyle(found);
        let text = style !== 'other' ? applyStyle(repl, style) : repl;
        if (!whole && style === 'other') text = applyStyle(repl, /^\p{Lu}/u.test(found) ? 'pascal' : 'camel');
        this.pushUndo();
        const caret = this.caret;
        this.replace(hit.start, hit.end, text);
        this.spans.push({ id: nextSpanId++, start: hit.start, end: hit.start + text.length, kind: 'corrected', text, alternatives: [found], confidence: 1 });
        // Keep dictating where the caret was.
        this.caret = caret >= hit.end ? caret + text.length - (hit.end - hit.start) : caret;
        return done(true, `Replaced “${found}” with “${text}”`);
      }
      case Command.Delete: {
        const target = ev.command_target ?? '';
        const hit = findSpoken(this.value, target, this.caret);
        if (!hit) return dictate(`“${target}” is not in the draft`);
        this.pushUndo();
        const found = this.value.slice(hit.start, hit.end);
        const caret = this.caret;
        this.removeTidy(hit.start, hit.end);
        this.caret = caret >= hit.end ? caret - (hit.end - hit.start) : Math.min(caret, this.value.length);
        this.caret = Math.min(this.caret, this.value.length);
        return done(true, `Deleted “${found}”`);
      }
      case Command.DeleteLastWord: {
        const before = this.value.slice(0, this.caret);
        const m = /(\s*)(\S+)\s*$/.exec(before);
        if (!m) return done(false, 'Nothing to delete');
        this.pushUndo();
        this.replace(m.index, this.caret, '');
        return done(true, 'Deleted the last word');
      }
      case Command.DeleteLastSentence: {
        const before = this.value.slice(0, this.caret).replace(/\s+$/, '');
        if (!before) return done(false, 'Nothing to delete');
        let s = before.length - 1;
        while (s > 0 && !/[.!?\n]/.test(before[s - 1])) s--;
        while (s > 0 && /\s/.test(before[s - 1]) && before[s - 1] !== '\n') s--;
        this.pushUndo();
        this.replace(s, this.caret, '');
        return done(true, 'Deleted the last sentence');
      }
      case Command.BulletList:
      case Command.NumberedList: {
        const ordered = kind === Command.NumberedList;
        // This take's text, or else the paragraph before the caret.
        let start = this.take && this.take.origin < this.caret ? this.take.origin : -1;
        if (start < 0) {
          const before = this.value.slice(0, this.caret);
          const p = before.lastIndexOf('\n\n');
          start = p < 0 ? 0 : p + 2;
        }
        while (start < this.caret && /\s/.test(this.value[start])) start++;
        const list = listify(this.value.slice(start, this.caret), ordered);
        if (!list) return done(false, 'Need at least two items for a list');
        this.pushUndo();
        const lead = start > 0 && this.value[start - 1] !== '\n' ? '\n' : '';
        this.replace(start, this.caret, lead + list);
        return done(true, ordered ? 'Numbered list' : 'Bulleted list');
      }
      case Command.Send:
        return { send: true, command: { kind, applied: true, label: 'Send' } };
      case Command.Clear:
        this.pushUndo();
        this.replace(0, this.value.length, '');
        return done(true, 'Cleared the draft');
      default:
        return dictate('Unknown command');
    }
  }

  private insertAtCaret(text: string) {
    if (!text) return;
    const before = this.value[this.caret - 1];
    const lead = before && !/\s/.test(before) ? ' ' : '';
    this.pushUndo();
    this.replace(this.caret, this.caret, lead + text);
  }

  /** Remove [start, end) and the extra space it leaves ("a  b", " ."). */
  private removeTidy(start: number, end: number) {
    let s = start;
    let e = end;
    if (this.value[e] === ' ' && (s === 0 || /\s/.test(this.value[s - 1]))) e++;
    else if (s > 0 && this.value[s - 1] === ' ' && (e >= this.value.length || /[\s.,;:!?]/.test(this.value[e]))) s--;
    this.replace(s, e, '');
  }
}
