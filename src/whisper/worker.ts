/// <reference lib="webworker" />
import * as tf from '@huggingface/transformers';
import { createWhisperRunner, type WhisperRunner } from './core';

let runner: WhisperRunner | null = null;
const post = (m: unknown, transfer: Transferable[] = []) => (self as unknown as DedicatedWorkerGlobalScope).postMessage(m, transfer);

self.onmessage = async (e: MessageEvent) => {
  const m = e.data;
  try {
    if (m.type === 'load') {
      runner ??= createWhisperRunner(tf, m.config);
      await runner.load((p) => post({ id: m.id, type: 'progress', progress: p }));
      post({ id: m.id, type: 'done' });
    } else if (m.type === 'transcribe') {
      if (!runner) throw new Error('Whisper worker used before load()');
      const result = await runner.transcribe(m.audio, m.req);
      post({ id: m.id, type: 'done', result });
    }
  } catch (err: any) {
    post({ id: m.id, type: 'error', message: String(err?.message ?? err) });
  }
};
