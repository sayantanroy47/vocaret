import type { StreamEngine } from '../types';
import { alignHypotheses } from './consensus';

export interface WebSpeechOptions {
  lang?: string;
  maxAlternatives?: number;
  /** Ask the browser to keep audio on-device where supported (Chrome `processLocally`). */
  preferLocal?: boolean;
}

/**
 * Browser speech recognition. Zero setup, but in Chrome audio is sent to
 * Google unless on-device recognition is available; treat as a fallback for
 * enterprise use. Phrase-level n-best is aligned into per-word confidence.
 */
export function webSpeechEngine(opts: WebSpeechOptions = {}): StreamEngine {
  const SR = () => (globalThis as any).SpeechRecognition ?? (globalThis as any).webkitSpeechRecognition;
  return {
    kind: 'stream',
    id: 'web-speech',
    ownsMicrophone: true,
    async load() {
      if (!SR()) throw new Error('This browser has no SpeechRecognition API.');
    },
    async open(cb) {
      const Ctor = SR();
      if (!Ctor) throw new Error('This browser has no SpeechRecognition API.');
      const rec = new Ctor();
      rec.continuous = true;
      rec.interimResults = true;
      rec.maxAlternatives = opts.maxAlternatives ?? 4;
      rec.lang = opts.lang ?? cb.language ?? (typeof navigator !== 'undefined' ? navigator.language : 'en-US');
      if (opts.preferLocal && 'processLocally' in rec) rec.processLocally = true;
      // Contextual biasing where the browser supports it.
      const Phrase = (globalThis as any).SpeechRecognitionPhrase;
      if (Phrase && 'phrases' in rec && cb.hints.length) {
        try {
          rec.phrases = cb.hints.slice(0, 50).map((h) => new Phrase(h, 5));
        } catch {}
      }
      let stopping = false;
      let ended: () => void = () => {};
      rec.onresult = (e: any) => {
        for (let i = e.resultIndex; i < e.results.length; i++) {
          const res = e.results[i];
          const hyps = Array.from({ length: res.length }, (_, k) => ({ text: res[k].transcript, confidence: res[k].confidence }));
          if (res.isFinal) cb.onFinal(alignHypotheses(hyps));
          else cb.onPartial(hyps[0].text.trim().split(/\s+/).map((t: string) => ({ text: t, confidence: 1 })));
        }
      };
      rec.onerror = (e: any) => {
        if (e.error === 'no-speech' || e.error === 'aborted') return;
        const err = new Error(`Speech recognition error: ${e.error}`);
        if (e.error === 'not-allowed') err.name = 'NotAllowedError';
        cb.onError(err);
      };
      rec.onend = () => {
        ended();
        if (!stopping) cb.onEnd?.();
      };
      rec.start();
      return {
        end: () =>
          new Promise<void>((resolve) => {
            stopping = true;
            ended = resolve;
            rec.stop();
          }),
        abort: () => {
          stopping = true;
          rec.abort();
        },
      };
    },
  };
}
