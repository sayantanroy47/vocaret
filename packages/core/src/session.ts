import type { Action, ComposerAdapter, LoadProgress, Plan, StreamHandle, SttEngine, VocabSource, Word } from './types';
import { startCapture, type Capture } from './audio/capture';
import { concat, Vad, type VadOptions } from './audio/vad';
import { fitInsertion, snapCaret } from './doc/insert';
import { DraftTracker, type LiveSpan } from './doc/tracker';
import { buildInsert, processUtterance } from './pipeline';
import { startsWithRepairCue, type CleanupOptions } from './pipeline/cleanup';
import type { CommandOptions } from './pipeline/commands';
import { applyStyle, detectStyle, findSpoken, wordAt } from './pipeline/ground';
import { compileVocab, resolveVocab, type VocabOptions, type Vocabulary } from './pipeline/vocab';
import { norm, toToks, wordsFromMarkup, wordsFromText } from './text/tokens';

export interface DictationOptions {
  engine: SttEngine;
  adapter: ComposerAdapter;
  /** Terms from your harness: open files, symbols, agents, slash commands. A function is re-read every utterance. */
  vocabulary?: VocabSource;
  vocab?: VocabOptions;
  cleanup?: CleanupOptions | false;
  commands?: CommandOptions;
  /** Spoken symbols to characters ("src slash app dot tsx", "dash dash watch"). Default true. */
  symbols?: boolean;
  /** Words below this confidence get underlined. Default 0.6. */
  underlineBelow?: number;
  vad?: Partial<VadOptions>;
  /** 'continuous' segments on pauses; 'push-to-talk' decodes once on stop(). */
  mode?: 'continuous' | 'push-to-talk';
  /** Live preview while speaking (batch engines). Default true, every 900 ms. */
  interim?: boolean | { intervalMs?: number };
  /** Grace period after "send it" during which "cancel" or Esc stops the send. Default 1500 ms. */
  submitDelayMs?: number;
  onSubmit?: () => void;
  onEvent?: (e: DictationEvent) => void;
  /** Characters of draft before the caret passed to the engine as context. Default 240. */
  contextChars?: number;
  language?: string;
  deviceId?: string;
  /** Max vocabulary terms sent to the engine as hints. Default 80. */
  maxHints?: number;
}

export type DictationStatus = 'idle' | 'loading' | 'listening' | 'processing' | 'error';

export interface Toast {
  id: number;
  text: string;
  undoable: boolean;
}

export interface DictationState {
  status: DictationStatus;
  speaking: boolean;
  /** Interim transcript of the utterance in progress. */
  partial: string;
  /** Model load progress 0..1 while status is 'loading'. */
  progress?: number;
  error?: string;
  pendingSubmit: boolean;
  toast?: Toast;
  spans: readonly LiveSpan[];
  /** Utterances waiting to be decoded. */
  queued: number;
}

export type DictationEvent =
  | { type: 'utterance'; words: Word[]; plan: Plan; audioMs?: number; decodeMs?: number }
  | { type: 'action'; action: Action; label: string }
  | { type: 'error'; error: Error };

const HALLUCINATIONS = new Set(['thankyou', 'thanks', 'thanksforwatching', 'you', 'bye', 'byebye', 'blankaudio', 'silence', 'music', 'okay', 'yeah', 'mhm', 'mmhmm', 'uhhuh', 'hmm', 'oh', 'ah', 'uh', 'um']);

export class Dictation {
  readonly tracker: DraftTracker;
  private o: DictationOptions;
  private state: DictationState = { status: 'idle', speaking: false, partial: '', pendingSubmit: false, spans: [], queued: 0 };
  private listeners = new Set<() => void>();
  private levelListeners = new Set<(level: number) => void>();
  private level = 0;
  private capture: Capture | null = null;
  private vad: Vad | null = null;
  private pttChunks: Float32Array[] = [];
  private stream: StreamHandle | null = null;
  private queue: { audio: Float32Array; voicedMs?: number }[] = [];
  private decoding = false;
  private interimBusy = false;
  private lastInterim = 0;
  private loaded = false;
  private applying = false;
  private submitTimer: ReturnType<typeof setTimeout> | null = null;
  private toastTimer: ReturnType<typeof setTimeout> | null = null;
  private unsub: () => void;
  private vocabCache: { src: unknown; vocab: Vocabulary } | null = null;
  private wantListening = false;
  private toastId = 0;
  /** The last plain dictation, so a following "No wait, …" utterance can correct it. */
  private lastDictation: { words: Word[]; historyId: number; text: string; at: number } | null = null;

  constructor(options: DictationOptions) {
    this.o = options;
    this.tracker = new DraftTracker(options.adapter.getText());
    this.unsub = options.adapter.subscribe(() => this.onComposerChange());
  }

  /** Update options without recreating the session (React passes fresh callbacks every render). */
  setOptions(patch: Partial<Omit<DictationOptions, 'adapter' | 'engine'>>) {
    this.o = { ...this.o, ...patch };
  }

  get adapter() {
    return this.o.adapter;
  }
  get engine() {
    return this.o.engine;
  }

  /* ------------------------------ store ----------------------------- */

  getState = (): DictationState => this.state;

  subscribe = (fn: () => void): (() => void) => {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  };

  /** Mic level 0..1 at frame rate, outside React state to avoid re-renders. */
  subscribeLevel(fn: (level: number) => void): () => void {
    this.levelListeners.add(fn);
    return () => this.levelListeners.delete(fn);
  }

  private set(patch: Partial<DictationState>) {
    this.state = { ...this.state, ...patch, spans: this.tracker.spans.slice() };
    this.listeners.forEach((l) => l());
  }

  private onComposerChange() {
    if (this.applying) return;
    const text = this.o.adapter.getText();
    if (text !== this.tracker.text) {
      this.tracker.sync(text);
      this.set({});
    } else {
      // selection-only change: listeners (overlay) may want to re-evaluate the active span
      this.listeners.forEach((l) => l());
    }
  }

  /* ---------------------------- lifecycle ---------------------------- */

  async load(): Promise<void> {
    if (this.loaded || !this.o.engine.load) {
      this.loaded = true;
      return;
    }
    this.set({ status: 'loading', progress: 0, error: undefined });
    try {
      await this.o.engine.load((p: LoadProgress) => this.set({ progress: p.progress }));
      this.loaded = true;
      this.set({ status: this.capture || this.stream ? 'listening' : 'idle', progress: undefined });
    } catch (e) {
      this.fail(e);
      throw e;
    }
  }

  async start(): Promise<void> {
    if (this.wantListening) return;
    this.wantListening = true;
    try {
      await this.load();
      if (!this.wantListening) return;
      const engine = this.o.engine;
      if (engine.kind === 'stream') {
        await this.openStream();
        if (!engine.ownsMicrophone) await this.openMic((f) => this.stream?.push?.(f));
      } else {
        this.vad = new Vad(this.o.vad);
        this.pttChunks = [];
        await this.openMic((f, r) => this.onBatchFrame(f, r));
      }
      this.set({ status: 'listening', error: undefined, partial: '' });
    } catch (e) {
      this.wantListening = false;
      this.closeMic();
      this.fail(e);
    }
  }

  /** Stop listening; the utterance in progress is still transcribed. */
  async stop(): Promise<void> {
    if (!this.wantListening) return;
    this.wantListening = false;
    if (this.o.engine.kind === 'stream') {
      this.closeMic();
      const s = this.stream;
      this.stream = null;
      await s?.end().catch((e) => this.fail(e));
    } else {
      if (this.o.mode === 'push-to-talk') {
        const audio = concat(this.pttChunks);
        this.pttChunks = [];
        if (audio.length > 16000 * 0.25) this.enqueue(audio);
      } else {
        const ev = this.vad?.flush();
        if (ev?.type === 'end') this.enqueue(ev.audio, ev.voicedMs);
      }
      this.closeMic();
    }
    this.emitLevel(0);
    this.set({ status: this.decoding || this.queue.length ? 'processing' : 'idle', speaking: false, partial: '' });
  }

  toggle(): Promise<void> {
    return this.wantListening ? this.stop() : this.start();
  }

  /** Stop and discard anything not yet transcribed. */
  cancel() {
    this.wantListening = false;
    this.queue = [];
    this.closeMic();
    this.stream?.abort();
    this.stream = null;
    this.emitLevel(0);
    this.set({ status: 'idle', speaking: false, partial: '', queued: 0 });
  }

  dispose() {
    this.cancel();
    this.clearSubmit();
    if (this.toastTimer) clearTimeout(this.toastTimer);
    this.unsub();
    this.listeners.clear();
    this.levelListeners.clear();
  }

  get listening() {
    return this.wantListening;
  }

  private async openMic(onFrame: (f: Float32Array, rms: number) => void) {
    this.capture = await startCapture({
      deviceId: this.o.deviceId,
      onFrame: (f, r) => {
        this.emitLevel(Math.min(1, r / 0.12));
        onFrame(f, r);
      },
    });
  }

  private closeMic() {
    this.capture?.stop();
    this.capture = null;
    this.vad?.reset();
  }

  private emitLevel(l: number) {
    this.level = Math.max(l, this.level * 0.8);
    if (l === 0) this.level = 0;
    this.levelListeners.forEach((fn) => fn(this.level));
  }

  private async openStream() {
    const engine = this.o.engine;
    if (engine.kind !== 'stream') return;
    const vocab = this.vocabulary();
    this.stream = await engine.open({
      hints: vocab.hints.slice(0, this.o.maxHints ?? 80),
      context: this.context(),
      language: this.o.language,
      onPartial: (words) => this.set({ partial: words.map((w) => w.text).join(' '), speaking: true }),
      onFinal: (words) => {
        this.set({ partial: '', speaking: false });
        this.handleWords(words);
      },
      onError: (e) => this.fail(e),
      onEnd: () => {
        // browser recognisers end on their own after silence; resume if the user didn't stop
        if (this.wantListening) {
          this.stream = null;
          void this.openStream().catch((e) => this.fail(e));
        }
      },
    });
  }

  /* ------------------------------ audio ------------------------------ */

  private onBatchFrame(frame: Float32Array, rms: number) {
    if (this.o.mode === 'push-to-talk') {
      this.pttChunks.push(frame);
      if (!this.state.speaking && rms > 0.02) this.set({ speaking: true });
      return;
    }
    const ev = this.vad!.push(frame, rms);
    if (ev?.type === 'start') this.set({ speaking: true });
    else if (ev?.type === 'end') {
      this.set({ speaking: false, partial: '' });
      this.enqueue(ev.audio, ev.voicedMs);
    } else if (ev?.type === 'drop') this.set({ speaking: false, partial: '' });
    else if (this.vad!.isSpeaking) this.maybeInterim();
  }

  private maybeInterim() {
    const engine = this.o.engine;
    const cfg = this.o.interim ?? true;
    if (!cfg || engine.kind !== 'batch' || engine.supportsPartial === false) return;
    const every = typeof cfg === 'object' ? (cfg.intervalMs ?? 900) : 900;
    const now = Date.now();
    if (this.interimBusy || this.decoding || now - this.lastInterim < every) return;
    const audio = this.vad!.current();
    if (!audio || audio.length < 16000 * 0.6) return;
    this.lastInterim = now;
    this.interimBusy = true;
    engine
      .transcribe(audio, { hints: this.vocabulary().hints.slice(0, this.o.maxHints ?? 80), context: this.context(), partial: true, language: this.o.language })
      .then((r) => {
        if (this.state.speaking) this.set({ partial: r.words.map((w) => w.text).join(' ') });
      })
      .catch(() => {})
      .finally(() => (this.interimBusy = false));
  }

  /** Transcribe a clip you already have (file upload, host-side VAD, tests). 16 kHz mono. */
  async feedAudio(pcm: Float32Array): Promise<void> {
    await this.load();
    this.enqueue(pcm);
    await this.idle();
  }

  /** Run text through the pipeline as if it were heard. Supports `word~0.3[alt|alt]` markup. */
  feedText(markup: string) {
    this.handleWords(wordsFromMarkup(markup));
  }

  /** Resolves when the decode queue is empty. */
  idle(): Promise<void> {
    return new Promise((resolve) => {
      const check = () => {
        if (!this.decoding && !this.queue.length) {
          un();
          resolve();
        }
      };
      const un = this.subscribe(check);
      check();
    });
  }

  private enqueue(audio: Float32Array, voicedMs?: number) {
    this.queue.push({ audio, voicedMs });
    this.set({ queued: this.queue.length });
    void this.pump();
  }

  private async pump() {
    if (this.decoding) return;
    const engine = this.o.engine;
    if (engine.kind !== 'batch') return;
    const job = this.queue.shift();
    if (!job) return;
    this.decoding = true;
    if (!this.wantListening) this.set({ status: 'processing', queued: this.queue.length });
    else this.set({ queued: this.queue.length });
    try {
      const vocab = this.vocabulary();
      const t0 = performance.now();
      const res = await engine.transcribe(job.audio, {
        hints: vocab.hints.slice(0, this.o.maxHints ?? 80),
        context: this.context(),
        language: this.o.language,
      });
      const decodeMs = performance.now() - t0;
      const audioMs = (job.audio.length / 16000) * 1000;
      if (!this.isHallucination(res.words, job.voicedMs ?? audioMs)) this.handleWords(res.words, { audioMs, decodeMs });
    } catch (e) {
      this.fail(e);
    } finally {
      this.decoding = false;
      if (this.queue.length) void this.pump();
      else this.set({ status: this.wantListening ? 'listening' : this.state.status === 'error' ? 'error' : 'idle', queued: 0 });
    }
  }

  private isHallucination(words: Word[], voicedMs: number): boolean {
    const n = norm(words.map((w) => w.text).join(''));
    if (!n) return true;
    if (/^[\[(].*[\])]$/.test(words.map((w) => w.text).join(' ').trim())) return true; // [BLANK_AUDIO], (music)
    if (HALLUCINATIONS.has(n) && voicedMs < 900) return true;
    // Breaths, keyboard clicks and background voices decode as a few words the
    // engine is unsure of. Real speech has at least one word it is sure about.
    return words.length <= 3 && Math.max(...words.map((w) => w.confidence)) < 0.5;
  }

  /* ----------------------------- pipeline ---------------------------- */

  private vocabulary(): Vocabulary {
    const src = this.o.vocabulary;
    if (typeof src === 'function') return compileVocab(resolveVocab(src));
    if (this.vocabCache?.src !== src) this.vocabCache = { src, vocab: compileVocab(resolveVocab(src)) };
    return this.vocabCache!.vocab;
  }

  private context(): string {
    const n = this.o.contextChars ?? 240;
    if (!n) return '';
    const sel = this.o.adapter.getSelection();
    return this.o.adapter.getText().slice(Math.max(0, sel.start - n), sel.start);
  }

  private handleWords(words: Word[], meta: { audioMs?: number; decodeMs?: number } = {}) {
    if (!words.length) return;
    const opts = {
      vocabulary: this.vocabulary(),
      vocab: this.o.vocab,
      cleanup: this.o.cleanup,
      commands: this.o.commands,
      symbols: this.o.symbols,
      underlineBelow: this.o.underlineBelow,
    };
    const prev = this.lastDictation;
    this.lastDictation = null;

    // "…sessions to Redis." <pause> "No wait, actually Postgres." arrives as two
    // utterances. Re-run both together and rewrite the first one in place.
    if (prev && this.o.cleanup !== false && this.o.cleanup?.repairs !== false && Date.now() - prev.at < 30000 && startsWithRepairCue(words)) {
      const range = this.lastDictationRange(prev);
      if (range) {
        const merged = [...prev.words, ...words];
        const plan = processUtterance(merged, opts);
        const only = plan.actions.length === 1 ? plan.actions[0] : null;
        if (only?.type === 'insert' && plan.trace.some((t) => t.stage === 'repair')) {
          this.o.onEvent?.({ type: 'utterance', words: merged, plan, ...meta });
          this.insert(only, range);
          this.rememberDictation(merged);
          return;
        }
      }
    }

    const plan = processUtterance(words, opts);
    this.o.onEvent?.({ type: 'utterance', words, plan, ...meta });
    for (const a of plan.actions) this.execute(a);
    if (plan.actions.length === 1 && plan.actions[0].type === 'insert') this.rememberDictation(words);
  }

  private rememberDictation(words: Word[]) {
    const h = this.tracker.history[this.tracker.history.length - 1];
    if (!h || h.kind !== 'insert') return;
    this.lastDictation = { words, historyId: h.id, text: this.o.adapter.getText().slice(h.start, h.end), at: Date.now() };
  }

  /** Where the last dictation sits, if nothing has touched it and the caret is still right after it. */
  private lastDictationRange(prev: NonNullable<Dictation['lastDictation']>): { start: number; end: number } | null {
    const h = this.tracker.history[this.tracker.history.length - 1];
    if (!h || h.id !== prev.historyId) return null;
    const doc = this.o.adapter.getText();
    if (doc.slice(h.start, h.end) !== prev.text) return null;
    const sel = this.o.adapter.getSelection();
    if (sel.start !== sel.end || sel.start < h.end || doc.slice(h.end, sel.start).trim()) return null;
    return { start: h.start, end: sel.start };
  }

  /* ----------------------------- actions ----------------------------- */

  private execute(a: Action) {
    const ad = this.o.adapter;
    switch (a.type) {
      case 'insert':
        return this.insert(a);
      case 'newline': {
        const sel = ad.getSelection();
        const doc = ad.getText();
        // trim trailing spaces before the break
        let start = sel.start;
        while (start > 0 && doc[start - 1] === ' ') start--;
        this.replaceTracked(start, sel.end, a.text, 'insert', a.text === '\n' ? 'New line' : 'New paragraph');
        return this.report(a, a.text === '\n' ? 'New line' : 'New paragraph');
      }
      case 'undo-last':
        return this.undoLast();
      case 'replace': {
        const doc = ad.getText();
        const caret = ad.getSelection().start;
        let hit = findSpoken(doc, a.target, caret);
        if (!hit && a.target.length > 1 && /^(the|a|an)$/i.test(a.target[0])) hit = findSpoken(doc, a.target.slice(1), caret);
        if (!hit) return this.dictateFallback(a.fallback);
        const matched = doc.slice(hit.start, hit.end);
        const word = wordAt(doc, hit.start);
        const whole = word.start === hit.start && word.end === hit.end;
        const style = detectStyle(matched);
        let text: string;
        if (!whole) text = applyStyle(a.replacement, /^\p{Lu}/u.test(matched) ? 'pascal' : 'camel');
        else if (['camel', 'pascal', 'snake', 'kebab', 'constant'].includes(style)) text = applyStyle(a.replacement, style);
        else {
          text = a.replacement.join(' ');
          if (/^\p{Lu}/u.test(matched) && /^\p{Ll}/u.test(text)) text = text[0].toUpperCase() + text.slice(1);
        }
        const label = `Replaced “${short(matched)}” → “${short(text)}”`;
        const next = this.replaceTracked(hit.start, hit.end, text, 'edit', label);
        this.tracker.addSpans(hit.start, [{ start: 0, end: text.length, kind: 'repair', confidence: 0.8, alternatives: [matched], original: matched }], next);
        this.toast(label, true);
        return this.report(a, label);
      }
      case 'delete': {
        const doc = ad.getText();
        const caret = ad.getSelection().start;
        let range: { start: number; end: number } | null = null;
        if (a.target === 'last-word') {
          const m = doc.slice(0, caret).match(/(\S+)\s*$/);
          if (m) range = { start: caret - m[0].length, end: caret };
        } else if (a.target === 'last-sentence') {
          const before = doc.slice(0, caret).replace(/\s+$/, '');
          const idx = Math.max(before.search(/[^.!?\n]*[.!?]?$/), 0);
          range = { start: idx, end: caret };
        } else {
          range = findSpoken(doc, a.target, caret);
          if (!range && a.target.length > 1 && /^(the|a|an)$/i.test(a.target[0])) range = findSpoken(doc, a.target.slice(1), caret);
        }
        if (!range) return this.dictateFallback(a.fallback);
        // swallow one neighbouring space
        if (doc[range.start - 1] === ' ' && (doc[range.end] === ' ' || range.end === doc.length || /[.,;:!?]/.test(doc[range.end] ?? ''))) range.start--;
        else if (doc[range.end] === ' ' && range.start === 0) range.end++;
        const removed = doc.slice(range.start, range.end).trim();
        const label = `Deleted “${short(removed)}”`;
        this.replaceTracked(range.start, range.end, '', 'edit', label);
        this.toast(label, true);
        return this.report(a, label);
      }
      case 'listify': {
        const doc = ad.getText();
        const last = [...this.tracker.history].reverse().find((h) => h.kind === 'insert' && h.end > h.start);
        let start: number;
        let end: number;
        if (last) ({ start, end } = last);
        else {
          end = ad.getSelection().start;
          start = doc.lastIndexOf('\n\n', end - 1) + 1;
          if (start > 0) start += 1;
        }
        const slice = doc.slice(start, end);
        const lead = slice.match(/^\s*/)?.[0] ?? '';
        const list = listify(slice.trim(), a.ordered);
        if (!list) return this.toast('Nothing to turn into a list', false);
        const prefix = start > 0 && doc[start - 1] !== '\n' && !lead.includes('\n') ? '\n' : lead.includes('\n') ? lead : '';
        const label = a.ordered ? 'Made a numbered list' : 'Made a list';
        this.replaceTracked(start, end, prefix + list, 'edit', label);
        this.toast(label, true);
        return this.report(a, label);
      }
      case 'submit': {
        if (!this.o.onSubmit) return this.toast('Say “send it” needs an onSubmit handler', false);
        const delay = this.o.submitDelayMs ?? 1500;
        this.clearSubmit();
        if (delay <= 0) return this.doSubmit();
        this.submitTimer = setTimeout(() => this.doSubmit(), delay);
        this.set({ pendingSubmit: true });
        return this.report(a, 'Sending');
      }
      case 'cancel-submit':
        if (this.state.pendingSubmit) {
          this.cancelSubmit();
          return this.report(a, 'Send cancelled');
        }
        return;
      case 'stop':
        void this.stop();
        return this.report(a, 'Stopped listening');
      case 'clear': {
        const doc = ad.getText();
        if (!doc) return;
        this.replaceTracked(0, doc.length, '', 'edit', 'Cleared the draft');
        this.toast('Cleared the draft', true);
        return this.report(a, 'Cleared the draft');
      }
    }
  }

  /** Insert dictated text at the caret, or over `range` (when correcting the previous dictation). */
  private insert(a: Extract<Action, { type: 'insert' }>, range?: { start: number; end: number }) {
    const ad = this.o.adapter;
    const doc = ad.getText();
    const sel = range ?? snapCaret(doc, ad.getSelection().start, ad.getSelection().end);
    const fit = fitInsertion(doc, sel.start, sel.end, a.text);
    const label = range ? `Corrected to “${short(a.text)}”` : `Inserted “${short(a.text)}”`;
    const next = this.replaceTracked(sel.start, sel.end, fit.text, 'insert', label);
    this.tracker.addSpans(
      sel.start + fit.shift,
      a.spans.filter((s) => s.end <= fit.text.length - fit.shift),
      next,
    );
    this.set({});
    this.report(a, range ? 'Corrected' : 'Inserted');
  }

  private report(action: Action, label: string) {
    this.o.onEvent?.({ type: 'action', action, label });
  }

  private dictateFallback(text: string) {
    this.execute(buildInsert(toToks(wordsFromText(text)), 0));
  }

  /** Replace through the adapter and keep spans/history aligned. Returns the new draft. */
  private replaceTracked(start: number, end: number, text: string, kind: 'insert' | 'edit', label: string): string {
    const ad = this.o.adapter;
    const doc = ad.getText();
    if (doc !== this.tracker.text) this.tracker.sync(doc);
    const before = doc.slice(start, end);
    this.applying = true;
    try {
      ad.replace(start, end, text);
    } finally {
      this.applying = false;
    }
    const next = ad.getText();
    const expected = doc.slice(0, start) + text + doc.slice(end);
    if (next === expected) this.tracker.apply({ start, removed: end - start, inserted: text.length }, next);
    else this.tracker.sync(next);
    this.tracker.pushHistory({ start, end: start + text.length, before, label, kind });
    return next;
  }

  /** Undo the last thing Parlance did (also what "scratch that" runs). */
  undoLast() {
    const h = this.tracker.history.pop();
    if (!h) return this.toast('Nothing to undo', false);
    // [start, end) includes the joining space we added, so this restores the draft exactly
    this.replaceTracked(h.start, h.end, h.before, 'edit', `Undid: ${h.label}`);
    this.tracker.history.pop(); // the undo itself is not undoable via "scratch that"
    this.toast(`Undid: ${h.label}`, false);
    this.set({});
  }

  /** Swap a span's text for one of its alternatives. The old text becomes an alternative. */
  chooseAlternative(spanId: number, alt: string) {
    const span = this.tracker.spans.find((s) => s.id === spanId);
    if (!span) return;
    const doc = this.o.adapter.getText();
    if (doc.slice(span.start, span.end) !== span.expect) return;
    const old = span.expect;
    const next = this.replaceTracked(span.start, span.end, alt, 'edit', `Changed “${short(old)}” → “${short(alt)}”`);
    this.tracker.addSpans(
      span.start,
      [{ ...span, start: 0, end: alt.length, alternatives: [old, ...span.alternatives.filter((a) => a !== alt)] }],
      next,
    );
    this.o.adapter.setSelection?.(span.start + alt.length, span.start + alt.length);
    this.set({});
  }

  /** Accept the text as is and remove the underline. */
  dismissSpan(spanId: number) {
    this.tracker.removeSpan(spanId);
    this.set({});
  }

  /** Remove all underlines (e.g. after the host sends the message). */
  clearAnnotations() {
    this.tracker.clear();
    this.set({});
  }

  /** The span after `pos` (wrapping), for "next uncertain word" keybindings. */
  nextSpan(pos: number): LiveSpan | undefined {
    const s = this.tracker.spans;
    return s.find((x) => x.start > pos) ?? s[0];
  }

  cancelSubmit() {
    this.clearSubmit();
    this.toast('Send cancelled', false);
  }

  private clearSubmit() {
    if (this.submitTimer) clearTimeout(this.submitTimer);
    this.submitTimer = null;
    if (this.state.pendingSubmit) this.set({ pendingSubmit: false });
  }

  private doSubmit() {
    this.submitTimer = null;
    this.set({ pendingSubmit: false });
    try {
      this.o.onSubmit?.();
    } finally {
      this.tracker.clear();
      this.tracker.text = this.o.adapter.getText();
      this.set({});
    }
  }

  private toast(text: string, undoable: boolean) {
    const t = { id: ++this.toastId, text, undoable };
    if (this.toastTimer) clearTimeout(this.toastTimer);
    this.toastTimer = setTimeout(() => {
      if (this.state.toast?.id === t.id) this.set({ toast: undefined });
    }, 4500);
    this.set({ toast: t });
  }

  private fail(e: unknown) {
    const err = e instanceof Error ? e : new Error(String(e));
    let msg = err.message;
    if (err.name === 'NotAllowedError') msg = 'Microphone permission was denied.';
    if (err.name === 'NotFoundError') msg = 'No microphone found.';
    this.o.onEvent?.({ type: 'error', error: err });
    this.set({ status: 'error', error: msg, speaking: false, partial: '' });
  }
}

export function createDictation(options: DictationOptions): Dictation {
  return new Dictation(options);
}

function short(s: string, n = 40) {
  const t = s.replace(/\s+/g, ' ').trim();
  return t.length > n ? t.slice(0, n - 1) + '…' : t;
}

/** "milk, eggs, and bread" → "- milk\n- eggs\n- bread". Keeps a lead-in ending with ":". */
export function listify(text: string, ordered: boolean): string | null {
  let lead = '';
  let body = text;
  const colon = text.indexOf(':');
  if (colon > 0 && colon < text.length - 1) {
    lead = text.slice(0, colon + 1).trim();
    body = text.slice(colon + 1);
  }
  let items = body
    .split(/(?<=[.!?])\s+/)
    .map((s) => s.trim())
    .filter(Boolean);
  if (items.length < 2) {
    items = body
      .replace(/[.!?]+$/, '')
      .split(/\s*,\s*|\s*;\s*|\s+(?:and|or|then)\s+(?=\S)/i)
      .map((s) => s.replace(/^(?:and|or|then)\s+/i, '').trim())
      .filter(Boolean);
  }
  if (items.length < 2) return null;
  const lines = items.map((it, i) => `${ordered ? `${i + 1}.` : '-'} ${it.replace(/[.,;]+$/, '').replace(/^\p{Ll}/u, (c) => c.toUpperCase())}`);
  return (lead ? lead + '\n' : '') + lines.join('\n');
}
