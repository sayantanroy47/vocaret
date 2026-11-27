export * from './types';
export { Dictation, createDictation, listify } from './session';
export type { DictationOptions, DictationState, DictationStatus, DictationEvent, Toast } from './session';

export { processUtterance, buildInsert, compileVocab, applyVocab } from './pipeline';
export type { PipelineOptions, Vocabulary, VocabOptions, CleanupOptions, CommandOptions } from './pipeline';
export { parseCommands } from './pipeline/commands';
export { findSpoken, applyStyle, detectStyle } from './pipeline/ground';
export { spokenForms, splitIdentifier } from './pipeline/spoken';

export { fitInsertion } from './doc/insert';
export { DraftTracker, diffEdit } from './doc/tracker';
export type { LiveSpan, HistoryEntry } from './doc/tracker';

export { textareaAdapter } from './adapters/textarea';
export { contentEditableAdapter } from './adapters/contenteditable';

export { startCapture, encodeWav, decodeToPcm, SAMPLE_RATE } from './audio/capture';
export { Vad } from './audio/vad';
export type { VadOptions } from './audio/vad';

export { webSpeechEngine } from './engines/webspeech';
export type { WebSpeechOptions } from './engines/webspeech';
export { httpEngine } from './engines/http';
export type { HttpEngineOptions } from './engines/http';
export { alignHypotheses } from './engines/consensus';

export { phoneticKey } from './text/phonetic';
export { wordsFromMarkup, wordsFromText } from './text/tokens';
