import type { BatchEngine, EngineResult, LoadProgress, TranscribeRequest } from '@parlance/core';
import { createWhisperRunner, type WhisperConfig, type WhisperRunner } from './core';

export type { WhisperConfig } from './core';
export { createWhisperRunner } from './core';

export interface WhisperEngineOptions extends WhisperConfig {
  /**
   * Run inference off the main thread (default in browsers). Pass a factory
   * if your bundler needs to construct the worker itself, e.g.
   * `() => new Worker(new URL('@parlance/whisper/worker', import.meta.url), { type: 'module' })`.
   */
  worker?: boolean | (() => Worker);
}

/**
 * On-device Whisper. Audio never leaves the machine; model files are fetched
 * once (from Hugging Face by default, or your own host via `env`) and cached.
 */
export function whisperEngine(opts: WhisperEngineOptions = {}): BatchEngine {
  const { worker: workerOpt, ...config } = opts;
  let impl: WhisperRunner | null = null;
  let worker: Worker | null = null;
  let loading: Promise<void> | null = null;

  const make = async (): Promise<WhisperRunner> => {
    const useWorker = workerOpt ?? (typeof window !== 'undefined' && typeof Worker !== 'undefined');
    if (!useWorker) {
      const tf = await import('@huggingface/transformers');
      return createWhisperRunner(tf, config);
    }
    worker = typeof workerOpt === 'function' ? workerOpt() : new Worker(new URL('./worker.ts', import.meta.url), { type: 'module' });
    return rpc(worker, config);
  };

  return {
    kind: 'batch',
    id: 'whisper',
    supportsPartial: true,
    load(onProgress?: (p: LoadProgress) => void) {
      loading ??= (async () => {
        impl ??= await make();
        await impl.load(onProgress);
      })().catch((e) => {
        loading = null;
        throw e;
      });
      return loading;
    },
    async transcribe(audio: Float32Array, req: TranscribeRequest): Promise<EngineResult> {
      await this.load!();
      const { signal: _s, ...rest } = req;
      return impl!.transcribe(audio, rest);
    },
    dispose() {
      worker?.terminate();
      worker = null;
      impl = null;
      loading = null;
    },
  };
}

function rpc(w: Worker, config: WhisperConfig): WhisperRunner {
  let seq = 0;
  const pending = new Map<number, { resolve: (v: any) => void; reject: (e: Error) => void; progress?: (p: LoadProgress) => void }>();
  w.onmessage = (e) => {
    const m = e.data;
    const p = pending.get(m.id);
    if (!p) return;
    if (m.type === 'progress') p.progress?.(m.progress);
    else if (m.type === 'done') {
      pending.delete(m.id);
      p.resolve(m.result);
    } else if (m.type === 'error') {
      pending.delete(m.id);
      p.reject(new Error(m.message));
    }
  };
  w.onerror = (e) => {
    const err = new Error(e.message || 'Whisper worker failed to start');
    pending.forEach((p) => p.reject(err));
    pending.clear();
  };
  const call = (msg: any, transfer: Transferable[] = [], progress?: (p: LoadProgress) => void) =>
    new Promise<any>((resolve, reject) => {
      const id = ++seq;
      pending.set(id, { resolve, reject, progress });
      w.postMessage({ ...msg, id }, transfer);
    });
  return {
    load: (onProgress) => call({ type: 'load', config }, [], onProgress),
    transcribe: (audio, req) => {
      const copy = audio.slice(0);
      return call({ type: 'transcribe', audio: copy, req }, [copy.buffer]);
    },
  };
}
