import type { BatchEngine, TranscribeRequest, Word } from '../types';
import { encodeWav } from '../audio/capture';
import { alignHypotheses } from './consensus';
import { wordsFromText } from '../text/tokens';

export interface HttpEngineOptions {
  /** Endpoint that accepts multipart/form-data: `audio` (WAV 16 kHz mono), `hints` (JSON), `context`, `language`. */
  url: string;
  /** Static headers or an async factory (for short-lived auth tokens). */
  headers?: Record<string, string> | (() => Record<string, string> | Promise<Record<string, string>>);
  /**
   * Map your server's JSON to words. Default understands
   * `{ words: [{ text, confidence, alternatives }] }`, `{ alternatives: [{ text, confidence }] }` (n-best)
   * and `{ text }`.
   */
  parse?: (json: any) => Word[];
  /** Allow interim decodes while the user speaks. Default false (one request per utterance). */
  partial?: boolean;
  fetch?: typeof fetch;
  id?: string;
}

/** Plug in an internal or cloud ASR service behind your own endpoint. */
export function httpEngine(opts: HttpEngineOptions): BatchEngine {
  const doFetch = opts.fetch ?? ((...a: Parameters<typeof fetch>) => fetch(...a));
  return {
    kind: 'batch',
    id: opts.id ?? 'http',
    supportsPartial: !!opts.partial,
    async transcribe(audio: Float32Array, req: TranscribeRequest) {
      const form = new FormData();
      form.append('audio', encodeWav(audio), 'utterance.wav');
      form.append('hints', JSON.stringify(req.hints));
      if (req.context) form.append('context', req.context);
      if (req.language) form.append('language', req.language);
      if (req.partial) form.append('partial', '1');
      const headers = typeof opts.headers === 'function' ? await opts.headers() : (opts.headers ?? {});
      const res = await doFetch(opts.url, { method: 'POST', body: form, headers, signal: req.signal });
      if (!res.ok) throw new Error(`ASR endpoint returned ${res.status}`);
      const json = await res.json();
      return { words: (opts.parse ?? defaultParse)(json) };
    },
  };
}

function defaultParse(json: any): Word[] {
  if (Array.isArray(json?.words))
    return json.words.map((w: any) => ({
      text: String(w.text ?? w.word ?? ''),
      confidence: typeof w.confidence === 'number' ? w.confidence : 1,
      alternatives: Array.isArray(w.alternatives) ? w.alternatives.map(String) : undefined,
      start: w.start,
      end: w.end,
    }));
  if (Array.isArray(json?.alternatives)) return alignHypotheses(json.alternatives);
  if (typeof json?.text === 'string') return wordsFromText(json.text);
  return [];
}
