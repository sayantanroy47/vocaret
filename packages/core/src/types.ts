/* ------------------------------------------------------------------ */
/*  Engine-facing types                                                */
/* ------------------------------------------------------------------ */

/** One recognised word. `text` may carry attached punctuation ("Redis,"). */
export interface Word {
  text: string;
  /** 0..1. Engines that cannot estimate confidence report 1. */
  confidence: number;
  /** Other plausible readings of this word, best first. */
  alternatives?: string[];
  /** Seconds from the start of the utterance, when the engine knows. */
  start?: number;
  end?: number;
}

export interface TranscribeRequest {
  /** Vocabulary terms worth biasing towards, most important first. */
  hints: string[];
  /** Tail of the draft before the caret, for continuity. */
  context?: string;
  /** True for cheap interim decodes while the user is still speaking. */
  partial?: boolean;
  language?: string;
  signal?: AbortSignal;
}

export interface EngineResult {
  words: Word[];
}

export interface LoadProgress {
  /** 0..1 overall, when known. */
  progress?: number;
  file?: string;
  status?: string;
}

/** An engine that receives a finished utterance (16 kHz mono PCM). */
export interface BatchEngine {
  kind: 'batch';
  id: string;
  /** Whether cheap interim decodes are worthwhile. Defaults to true. */
  supportsPartial?: boolean;
  load?(onProgress?: (p: LoadProgress) => void): Promise<void>;
  transcribe(audio: Float32Array, req: TranscribeRequest): Promise<EngineResult>;
  dispose?(): void;
}

export interface StreamCallbacks {
  hints: string[];
  context?: string;
  language?: string;
  onPartial(words: Word[]): void;
  onFinal(words: Word[]): void;
  onError(error: Error): void;
  /** Engine-initiated end (e.g. browser recogniser timed out). */
  onEnd?(): void;
}

export interface StreamHandle {
  /** Called with 16 kHz mono frames unless the engine owns the microphone. */
  push?(frame: Float32Array): void;
  end(): Promise<void>;
  abort(): void;
}

/** An engine that consumes audio continuously and reports words as it goes. */
export interface StreamEngine {
  kind: 'stream';
  id: string;
  /** True when the engine captures audio itself (e.g. the Web Speech API). */
  ownsMicrophone?: boolean;
  load?(onProgress?: (p: LoadProgress) => void): Promise<void>;
  open(cb: StreamCallbacks): Promise<StreamHandle>;
  dispose?(): void;
}

export type SttEngine = BatchEngine | StreamEngine;

/* ------------------------------------------------------------------ */
/*  Vocabulary                                                         */
/* ------------------------------------------------------------------ */

export type VocabKind = 'file' | 'symbol' | 'mention' | 'command' | 'term';

export interface VocabObject {
  /** Canonical form written into the composer, e.g. "useState.ts", "@reviewer". */
  term: string;
  /** Extra spoken forms, e.g. ["kube control", "kube cuddle"] for "kubectl". */
  spoken?: string[];
  kind?: VocabKind;
  /** Higher = more likely to be chosen and sent to the engine first. Default 1. */
  weight?: number;
}

export type VocabEntry = string | VocabObject;
export type VocabSource = VocabEntry[] | (() => VocabEntry[]);

/* ------------------------------------------------------------------ */
/*  Pipeline output                                                    */
/* ------------------------------------------------------------------ */

/**
 * - `uncertain`: the engine was unsure (low acoustic confidence).
 * - `vocab`:     words were rewritten to a vocabulary term.
 * - `repair`:    a spoken self-correction was applied ("X, no wait, Y").
 */
export type SpanKind = 'uncertain' | 'vocab' | 'repair';

/** Annotation over produced text. Offsets are relative to the text it belongs to. */
export interface Span {
  start: number;
  end: number;
  kind: SpanKind;
  confidence: number;
  /** Replacement candidates the user can pick, best first. */
  alternatives: string[];
  /** What was heard before Parlance changed it (vocab/repair spans). */
  original?: string;
}

export type Action =
  | { type: 'insert'; text: string; spans: Span[] }
  /**
   * Edits are grounded against the live draft when they run. If the target
   * can't be found, `fallback` is dictated instead: "replace the cache with
   * Redis" is just prose when there is no "cache" in the draft.
   */
  | { type: 'replace'; target: string[]; replacement: string[]; fallback: string }
  | { type: 'delete'; target: string[] | 'last-word' | 'last-sentence'; fallback: string }
  | { type: 'newline'; text: '\n' | '\n\n' }
  | { type: 'undo-last' }
  | { type: 'listify'; ordered: boolean }
  | { type: 'submit' }
  | { type: 'cancel-submit' }
  | { type: 'stop' }
  | { type: 'clear' };

export interface TraceStep {
  stage: 'engine' | 'cleanup' | 'vocab' | 'symbols' | 'repair' | 'command' | 'insert';
  text: string;
  detail?: string;
}

export interface Plan {
  actions: Action[];
  trace: TraceStep[];
}

/* ------------------------------------------------------------------ */
/*  Composer adapter                                                   */
/* ------------------------------------------------------------------ */

/**
 * The only thing Parlance needs from your composer. Built-ins exist for
 * <textarea> and plain contenteditable; rich editors (Lexical, ProseMirror,
 * TipTap, Monaco…) implement this over their own document model.
 */
export interface ComposerAdapter {
  getText(): string;
  /** Current selection as plain-text offsets. When unfocused, the last known one. */
  getSelection(): { start: number; end: number };
  /**
   * Replace [start, end) with `text` and put the caret after it.
   * Should go through the editor's own transaction/undo stack.
   */
  replace(start: number, end: number, text: string): void;
  /** Move the caret / selection (used after picking an alternative). */
  setSelection?(start: number, end: number): void;
  /** Notify on any text or selection change made by the user or the host. */
  subscribe(onChange: () => void): () => void;
  /** Viewport rects covering [start, end). Needed for underlines. */
  getRangeRects?(start: number, end: number): DOMRect[];
  /** Viewport rect of the composer, used to clip underlines and place the status pill. */
  getClientRect?(): DOMRect;
  focus?(): void;
  element?: HTMLElement;
}
