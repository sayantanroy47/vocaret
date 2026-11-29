import {
  applyStyle,
  detectStyle,
  diffEdit,
  findSpoken,
  listify,
  needsSpace,
  suggestTerms,
  utf16Offset,
  wholeWords,
  type Edit,
} from './text';

/* ------------------------------------------------------------------ */
/*  Engine events (as vocaret-cli stream / the C API report them)     */
/* ------------------------------------------------------------------ */

export const WORD_VOCABULARY = 1;
export const WORD_UNCERTAIN = 2;
export const WORD_REMOVED = 4;

export const JOIN_REPLACE = 4;

/** `vocaret_event.command` (VOCARET_COMMAND_*). */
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

/** One of the `Command` values. */
export type Command = (typeof Command)[keyof typeof Command];

/**
 * Which voice commands the draft applies: `true` every one, `false` none, or
 * a list. A command that is not enabled is dictated: its sentence
 * (`command_said`) goes in as text.
 */
export type CommandFilter = boolean | readonly Command[];

const COMMAND_NAMES: Record<number, string> = {
  1: 'New line',
  2: 'New paragraph',
  3: 'Scratch that',
  4: 'Replace',
  5: 'Delete',
  6: 'Delete the last word',
  7: 'Delete the last sentence',
  8: 'Bulleted list',
  9: 'Numbered list',
  10: 'Send',
  11: 'Clear',
};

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
  /** UTF-8 byte length of the settled prefix of `transcript`. */
  transcript_stable_bytes?: number;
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

/**
 * The live take's text in the draft: `[start, end)` is what the running
 * transcript rendered and the next event may re-render; `[start, settled)`
 * is settled, `[settled, end)` (the tail) can still change.
 */
export interface LiveRange {
  start: number;
  settled: number;
  end: number;
}

/** What `handle()` did, for the host's status line and its send button. */
export interface Effect {
  /** "Send it": the host submits the draft. */
  send?: boolean;
  /** A command that was applied, or dictated instead. */
  command?: {
    kind: number;
    /** The command edited the draft (or asked to send). */
    applied: boolean;
    label: string;
    /** Its sentence (`command_said`) was inserted as text instead. */
    dictated?: boolean;
    /** Not applied because the `commands` option leaves it out. */
    disabled?: boolean;
  };
}

export interface DraftOptions {
  /** Terms the harness knows; uncertain words get the sound-alikes as suggestions. */
  vocabulary?: () => readonly string[];
  /** Which voice commands to apply. Default `true` (all). */
  commands?: CommandFilter;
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
  /**
   * Where the last part of `consumed` sits in the draft, while it is still
   * there as dictated: a correction spoken after the command is applied to
   * it in place. Null once something else has edited it.
   */
  committed: { start: number; text: string } | null;
  /** The transcript last rendered. */
  last: string;
  /** Draft after the last FINAL: what "scratch that" goes back to. */
  afterFinal: Snapshot;
  /** How many undo steps existed when the take began: a cancelled take's steps are dropped. */
  undoDepth: number;
  /** Within the live region: the transcript text starts `lead` in, is `restLen` long, and its first `settledLen` are settled. */
  lead: number;
  restLen: number;
  settledLen: number;
  /**
   * Where the dictated text ended when the user typed right after it, or -1:
   * punctuation the engine adds next ("." of the final) goes there, not
   * after the user's text.
   */
  anchor: number;
}

const UNDO_LIMIT = 50;
let nextSpanId = 1;

/**
 * The draft and what dictation does to it, without a DOM: the text, the
 * caret, the live take, voice commands, undo, and annotation spans. The
 * `Composer` binds one to a textarea; tests drive it directly.
 *
 * A take runs from the mic turning on to FINISHED or CANCELLED. Its text sits at the caret
 * position the take started at; every PARTIAL and FINAL carries the take's
 * whole running transcript, so the region is re-rendered from it (this also
 * applies a correction that replaced an earlier utterance). A voice command
 * commits the region and edits the draft; later text continues after it.
 * CANCELLED removes the region: what was dictated since the take began, or
 * since its last voice command.
 *
 * "Scratch that" restores the draft as it was before the last dictation or
 * command. An edit made in between (the user typing, the host) is carried
 * into the restored text when it lies outside what that step changed; when it
 * overlaps, the step is dropped. Emptying the draft (a message was sent)
 * drops every step, so nothing from before it can come back.
 */
export class Draft {
  value = '';
  caret = 0;
  spans: Span[] = [];
  /** Which voice commands to apply; can be changed at any time. */
  commands: CommandFilter;
  private undoStack: Snapshot[] = [];
  private take: Take | null = null;
  /** `startTake()` was called while the previous take was still finishing. */
  private pendingTake = false;
  private readonly opts: DraftOptions;

  constructor(value = '', opts: DraftOptions = {}) {
    this.value = value;
    this.caret = value.length;
    this.opts = opts;
    this.commands = opts.commands ?? true;
  }

  get takeActive(): boolean {
    return !!this.take;
  }

  /** Where the running take writes next (the end of its live text), or null when no take is running. */
  get takeCaret(): number | null {
    const t = this.take;
    if (!t) return null;
    return t.restLen ? t.start + t.lead + t.restLen : t.start;
  }

  /** Whether `handle()` applies this command (see `commands`). */
  commandEnabled(kind: number): boolean {
    const c = this.commands;
    return c === true || (Array.isArray(c) && (c as readonly number[]).includes(kind));
  }

  /** Whether "scratch that" has something to undo. */
  get canUndo(): boolean {
    return this.undoStack.length > 0;
  }

  /* ---------------------------- editing ---------------------------- */

  /** Any change to the text (the user typing, or the host setting it). Keeps spans, undo and the take aligned. */
  setText(value: string, caret = value.length): void {
    const e = diffEdit(this.value, value);
    const before = this.value;
    this.edit(value, caret, e);
    if (!e) return;
    const t = this.take;
    if (!value) {
      // The draft was emptied (sent, or cleared by hand): nothing before it comes back.
      this.undoStack = [];
      if (t) {
        t.afterFinal = this.snapshot();
        t.undoDepth = 0;
      }
      return;
    }
    const rebased: Snapshot[] = [];
    let depth = 0;
    this.undoStack.forEach((s, i) => {
      const r = rebase(s, before, e, value);
      if (!r) return;
      rebased.push(r);
      if (t && i < t.undoDepth) depth++;
    });
    this.undoStack = rebased;
    if (t) {
      t.afterFinal = rebase(t.afterFinal, before, e, value) ?? this.snapshot();
      t.undoDepth = depth;
    }
  }

  /** Apply a change to the text; `e` is the edit it makes. */
  private edit(value: string, caret: number, e: Edit | null) {
    this.value = value;
    this.caret = Math.max(0, Math.min(caret, value.length));
    if (!e) return;
    this.shift(e, value.slice(e.start, e.start + e.inserted));
    const t = this.take;
    if (t) {
      const end = e.start + e.removed;
      const atLiveEnd = e.start === t.start + t.len && e.inserted > 0 && e.removed === 0;
      if (end <= t.start && !(t.len === 0 && atLiveEnd)) t.start += e.inserted - e.removed;
      else if (e.start < t.start + t.len || atLiveEnd || t.start > value.length) {
        // The host or the user edited the live text (or typed right after
        // it): keep what is there and continue after the edit.
        t.consumed = t.last;
        t.start = Math.min(e.start + e.inserted, value.length);
        t.len = 0;
        t.restLen = 0;
        t.anchor = atLiveEnd ? e.start : -1;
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
      if (t.anchor >= end) t.anchor += d;
      else if (t.anchor > e.start) t.anchor = -1;
      const c = t.committed;
      if (c) {
        if (c.start >= end) c.start += d;
        else if (e.start < c.start + c.text.length) t.committed = null; // edited: no longer what was dictated
      }
    }
  }

  /** Spans whose text is still where they say. */
  liveSpans(): Span[] {
    this.spans = this.spans.filter((s) => this.value.slice(s.start, s.end) === s.text);
    return this.spans;
  }

  /** Swap a span's text for an alternative; the old text becomes the alternative. The caret stays where it was. */
  choose(spanId: number, alt: string): void {
    const s = this.spans.find((x) => x.id === spanId);
    if (!s || this.value.slice(s.start, s.end) !== s.text) return;
    const before = this.snapshot();
    const old = s.text;
    const { start, end } = s;
    const caret = this.caret;
    const t = this.take;
    const liveEnd = t ? t.start + t.len : 0;
    this.replace(s.start, s.end, alt);
    if (t) {
      const d = alt.length - old.length;
      if (end <= t.start) t.start += d;
      else if (start < liveEnd) {
        // The word is in the live text. The next event would render the
        // transcript over it and undo the choice: commit what is there and
        // let the take continue after it.
        t.consumed = t.last;
        t.start = liveEnd + d;
        t.len = 0;
        t.restLen = 0;
        t.settledLen = 0;
      }
    }
    this.caret = caret >= end ? caret + alt.length - old.length : caret > start ? start + alt.length : caret;
    this.spans.push({ id: nextSpanId++, start, end: start + alt.length, kind: 'corrected', text: alt, alternatives: [old], confidence: 1 });
    this.pushUndo(before);
  }

  dismiss(spanId: number): void {
    this.spans = this.spans.filter((s) => s.id !== spanId);
  }

  /* ----------------------------- takes ----------------------------- */

  /**
   * The mic turned on: the take's text goes at the caret (replacing a
   * selection). Called while the previous take is still finishing (the mic
   * was turned off and on again before FINISHED), the new take begins when
   * that one ends, after its text.
   */
  startTake(selectionEnd = this.caret): void {
    if (this.take) {
      this.pendingTake = true;
      return;
    }
    // Taken before the selection goes, so "scratch that" brings it back.
    const before = this.snapshot();
    if (selectionEnd > this.caret) this.replace(this.caret, selectionEnd, '');
    this.take = {
      origin: this.caret,
      start: this.caret,
      len: 0,
      consumed: '',
      committed: null,
      last: '',
      afterFinal: before,
      undoDepth: this.undoStack.length,
      lead: 0,
      restLen: 0,
      settledLen: 0,
      anchor: -1,
    };
  }

  /** Handle one engine event; returns what the host should do. */
  handle(ev: EngineEvent): Effect {
    if (ev.kind === 'finished' || ev.kind === 'cancelled') {
      const t = this.take;
      if (t && ev.kind === 'cancelled') {
        // Nothing of a cancelled take is kept: its text goes, and so do the
        // undo steps that would bring parts of it back.
        this.replace(t.start, Math.min(t.start + t.len, this.value.length), '');
        this.undoStack.length = Math.min(this.undoStack.length, t.undoDepth);
      }
      this.take = null;
      if (this.pendingTake) {
        this.pendingTake = false;
        this.startTake();
      }
      return {};
    }
    if (ev.kind !== 'partial' && ev.kind !== 'final') return {};
    if (!this.take) this.startTake();
    const t = this.take!;
    const transcript = ev.transcript ?? ev.text ?? '';
    // Without a stable count, a partial's text is all unsettled and a final's all settled.
    const stable =
      ev.transcript_stable_bytes === undefined
        ? ev.kind === 'final'
          ? transcript.length
          : 0
        : utf16Offset(transcript, ev.transcript_stable_bytes);
    this.render(transcript, stable, ev.kind === 'final' && ev.join === JOIN_REPLACE);
    if (ev.kind !== 'final') return {};

    if (ev.text) {
      this.pushUndo(t.afterFinal);
      this.addSpans(ev);
    }
    t.afterFinal = this.snapshot();
    if (!ev.command) return {};

    // Commit the take's text so far, then edit the draft.
    t.consumed = ev.transcript ?? t.consumed;
    if (t.restLen) {
      const at = t.start + t.lead;
      t.committed = { start: at, text: this.value.slice(at, at + t.restLen) };
    }
    t.start += t.len;
    t.len = 0;
    t.restLen = 0;
    const effect = this.commandEnabled(ev.command) ? this.command(ev) : this.dictateCommand(ev);
    if (this.take) {
      this.take.start = this.caret;
      this.take.len = 0;
      this.take.restLen = 0;
      this.take.afterFinal = this.snapshot();
    }
    return effect;
  }

  /** The draft text of the current take so far. */
  takeText(): string {
    return this.take ? this.value.slice(this.take.origin, this.take.start + this.take.len) : '';
  }

  /**
   * Where the live take's text is, and which part of it is settled; null
   * when no take is running or nothing of it is live (after a command, or
   * after the user edited it).
   */
  liveRange(): LiveRange | null {
    const t = this.take;
    if (!t || !t.restLen) return null;
    const start = t.start + t.lead;
    const end = Math.min(start + t.restLen, this.value.length);
    if (end <= start) return null;
    return { start, settled: Math.min(start + t.settledLen, end), end };
  }

  private snapshot(): Snapshot {
    return { value: this.value, caret: this.caret };
  }

  /** Record the step from `before` to now. */
  private pushUndo(before: Snapshot) {
    if (before.value === this.value) return;
    this.undoStack.push(before);
    if (this.undoStack.length > UNDO_LIMIT) {
      this.undoStack.shift();
      if (this.take && this.take.undoDepth > 0) this.take.undoDepth--;
    }
  }

  /**
   * Re-render the live region from the running transcript; its first
   * `stable` characters are settled. `replaced`: this is a final that
   * replaces the one before it (the user corrected it in a new utterance).
   */
  private render(transcript: string, stable: number, replaced = false) {
    const t = this.take!;
    t.last = transcript;
    let from = 0;
    if (t.consumed) {
      if (transcript.startsWith(t.consumed)) from = t.consumed.length;
      else if (replaced) {
        // The corrected utterance was already committed by a voice command.
        // The transcript now ends with its corrected text and nothing is
        // live. Where the committed text is still in the draft as dictated,
        // correct it there; otherwise leave the draft as it is.
        const c = t.committed;
        const kept = c ? t.consumed.length - c.text.length : -1;
        if (
          c &&
          kept >= 0 &&
          t.consumed.endsWith(c.text) &&
          transcript.startsWith(t.consumed.slice(0, kept)) &&
          this.value.slice(c.start, c.start + c.text.length) === c.text
        ) {
          const fixed = transcript.slice(kept);
          this.patch(c.start, c.start + c.text.length, fixed);
          t.start += fixed.length - c.text.length;
          t.committed = { start: c.start, text: fixed };
        }
        t.consumed = transcript;
        from = transcript.length;
      } else {
        // The engine adjusted the committed part. Its last punctuation: keep
        // what follows the change. Anything earlier (a capital, say): the
        // committed part is as long as before, so keep what follows it.
        let p = 0;
        while (p < transcript.length && p < t.consumed.length && transcript[p] === t.consumed[p]) p++;
        from = Math.min(p >= t.consumed.length - 2 ? p : t.consumed.length, transcript.length);
        from += /^[.,;:!?。，、；：！？]*/u.exec(transcript.slice(from))![0].length;
      }
    }
    if (t.anchor >= 0) {
      // The user typed right after the dictated text: punctuation that
      // closes it belongs to it.
      const p = /^[.,;:!?…。，、；：！？]+/u.exec(transcript.slice(from))?.[0];
      if (p && t.anchor <= t.start) {
        this.replace(t.anchor, t.anchor, p);
        t.start += p.length;
        from += p.length;
        t.consumed = transcript.slice(0, from);
      }
      if (transcript.slice(from).trim()) t.anchor = -1;
    }
    from += /^\s*/.exec(transcript.slice(from))![0].length;
    const rest = transcript.slice(from);
    const before = this.value[t.start - 1];
    const after = this.value[t.start + t.len];
    const lead = rest && needsSpace(before, rest) ? ' ' : '';
    const trail = rest && after && /[\p{L}\p{N}]/u.test(after) && needsSpace(rest[rest.length - 1], after) ? ' ' : '';
    const text = lead + rest + trail;
    this.patch(t.start, t.start + t.len, text);
    t.len = text.length;
    t.lead = lead.length;
    t.restLen = rest.length;
    t.settledLen = Math.max(0, Math.min(stable - from, rest.length));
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
      const m = /^([("'\[“‘「『（]*)(.*?)([)"'\]”’.,;:!?…。，、；：！？」』）]*)$/su.exec(w.text)!;
      const core = m[2];
      if (!core) continue;
      const start = base + at + m[1].length;
      const end = start + core.length;
      if (w.original) {
        const heard = w.original.replace(/[.,;:!?。，、；：！？]+$/, '');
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

  /** A command the host turned off: its sentence is dictated. */
  private dictateCommand(ev: EngineEvent): Effect {
    const kind = ev.command!;
    const dictated = this.insertAtCaret(ev.command_said ?? '');
    return { command: { kind, applied: false, label: `${COMMAND_NAMES[kind] ?? 'Command'} is turned off`, dictated, disabled: true } };
  }

  private command(ev: EngineEvent): Effect {
    const kind = ev.command!;
    const said = ev.command_said ?? '';
    const before = this.snapshot();
    const done = (applied: boolean, label: string): Effect => {
      if (applied) this.pushUndo(before);
      return { command: { kind, applied, label } };
    };
    // Dictate the sentence when a command has nothing to act on.
    const dictate = (label: string): Effect => ({ command: { kind, applied: false, label, dictated: this.insertAtCaret(said) } });

    switch (kind) {
      case Command.NewLine:
      case Command.NewParagraph: {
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
        if (!s) return { command: { kind, applied: false, label: 'Nothing to undo' } };
        if (this.take) this.take.undoDepth = Math.min(this.take.undoDepth, this.undoStack.length);
        this.edit(s.value, s.caret, diffEdit(this.value, s.value));
        return { command: { kind, applied: true, label: 'Undone' } };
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
        // Part of a longer identifier ("use state" inside `useStateHook`): join in its style.
        if (!whole && style === 'other' && /[\p{Lu}\p{Ll}]/u.test(found))
          text = applyStyle(repl, /^\p{Lu}/u.test(found) ? 'pascal' : 'camel');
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
        const found = this.value.slice(hit.start, hit.end);
        const caret = this.caret;
        this.removeTidy(hit.start, hit.end);
        this.caret = caret >= hit.end ? caret - (hit.end - hit.start) : Math.min(caret, this.value.length);
        this.caret = Math.min(this.caret, this.value.length);
        return done(true, `Deleted “${found}”`);
      }
      case Command.DeleteLastWord: {
        const head = this.value.slice(0, this.caret);
        const m = /(\s*)(\S+)\s*$/.exec(head);
        if (!m) return done(false, 'Nothing to delete');
        this.replace(m.index, this.caret, '');
        return done(true, 'Deleted the last word');
      }
      case Command.DeleteLastSentence: {
        const head = this.value.slice(0, this.caret).replace(/\s+$/, '');
        if (!head) return done(false, 'Nothing to delete');
        let s = head.length - 1;
        while (s > 0 && !/[.!?\n。！？]/.test(head[s - 1])) s--;
        while (s > 0 && /\s/.test(head[s - 1]) && head[s - 1] !== '\n') s--;
        this.replace(s, this.caret, '');
        return done(true, 'Deleted the last sentence');
      }
      case Command.BulletList:
      case Command.NumberedList: {
        const ordered = kind === Command.NumberedList;
        // This take's text, or else the paragraph before the caret.
        let start = this.take && this.take.origin < this.caret ? this.take.origin : -1;
        if (start < 0) {
          const head = this.value.slice(0, this.caret);
          const p = head.lastIndexOf('\n\n');
          start = p < 0 ? 0 : p + 2;
        }
        while (start < this.caret && /\s/.test(this.value[start])) start++;
        const list = listify(this.value.slice(start, this.caret), ordered);
        if (!list) return done(false, 'Need at least two items for a list');
        const lead = start > 0 && this.value[start - 1] !== '\n' ? '\n' : '';
        this.replace(start, this.caret, lead + list);
        return done(true, ordered ? 'Numbered list' : 'Bulleted list');
      }
      case Command.Send:
        return { send: true, command: { kind, applied: true, label: 'Send' } };
      case Command.Clear:
        this.replace(0, this.value.length, '');
        return done(true, 'Cleared the draft');
      default:
        return dictate('Unknown command');
    }
  }

  /** Insert dictated text at the caret with the usual spacing; false when there is none. */
  private insertAtCaret(text: string): boolean {
    text = text.trim();
    if (!text) return false;
    const before = this.snapshot();
    const after = this.value[this.caret];
    const lead = needsSpace(this.value[this.caret - 1], text) ? ' ' : '';
    const trail = after && /[\p{L}\p{N}]/u.test(after) && needsSpace(text[text.length - 1], after) ? ' ' : '';
    this.replace(this.caret, this.caret, lead + text + trail);
    this.caret -= trail.length;
    this.pushUndo(before);
    return true;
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

/**
 * Carry an edit made to the draft (`before` -> `after` through `e`) over to
 * an earlier snapshot of it, so restoring the snapshot keeps that edit. Null
 * when the edit overlaps what changed between the snapshot and `before`.
 */
function rebase(snap: Snapshot, before: string, e: Edit, after: string): Snapshot | null {
  const pending = diffEdit(snap.value, before);
  const inserted = after.slice(e.start, e.start + e.inserted);
  const end = e.start + e.removed;
  let at: number;
  if (!pending) at = e.start;
  else {
    const pEnd = pending.start + pending.inserted; // in `before`
    if (end <= pending.start) at = e.start;
    else if (e.start >= pEnd) at = e.start - pending.inserted + pending.removed;
    else return null;
  }
  const value = snap.value.slice(0, at) + inserted + snap.value.slice(at + e.removed);
  const caret = snap.caret >= at + e.removed ? snap.caret + e.inserted - e.removed : Math.min(snap.caret, at);
  return { value, caret };
}
