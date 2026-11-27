import type { EngineResult, LoadProgress, TranscribeRequest, Word } from '@parlance/core';

/** Serializable config, shared by the in-thread runner and the worker. */
export interface WhisperConfig {
  /** Any transformers.js Whisper checkpoint. Default 'onnx-community/whisper-base.en' (~77 MB at q8). */
  model?: string;
  device?: 'auto' | 'webgpu' | 'wasm' | 'cpu';
  /** Default: q8 on wasm/cpu, { encoder: fp32, decoder: q4 } on WebGPU. */
  dtype?: string | Record<string, string>;
  /** For multilingual checkpoints. Default 'en'. */
  language?: string;
  /** Words below this confidence get alternatives via branch decoding. Default 0.7. */
  branchBelow?: number;
  /** Max words per utterance to branch on. Default 3. */
  maxBranches?: number;
  /** Token budget for glossary + draft context in the decoder prompt. Default 150. */
  promptTokens?: number;
  /** Self-hosting for locked-down networks. */
  env?: {
    remoteHost?: string;
    remotePathTemplate?: string;
    localModelPath?: string;
    allowRemoteModels?: boolean;
    allowLocalModels?: boolean;
    /** Where onnxruntime-web loads its .wasm files from (defaults to a public CDN). */
    wasmPaths?: string;
    cacheDir?: string;
    useBrowserCache?: boolean;
  };
}

interface StepTop {
  id: number;
  p: number;
}

interface GenTok {
  id: number;
  text: string;
  p: number;
  step: StepTop[];
}

export interface WhisperRunner {
  load(onProgress?: (p: LoadProgress) => void): Promise<void>;
  transcribe(audio: Float32Array, req: TranscribeRequest): Promise<EngineResult>;
}

/**
 * Whisper with three additions over a plain pipeline call:
 *
 * 1. **Logit probe** – a LogitsProcessor appended to generation records the
 *    softmax distribution at every step, giving real per-token confidence
 *    and runner-up tokens (case variants merged, so "Read"/"read" isn't
 *    counted as doubt).
 * 2. **Context prompt** – vocabulary and the tail of the draft go in as
 *    `<|startofprev|>` tokens, biasing the decoder itself towards
 *    `kubectl` rather than "Qabecl".
 * 3. **Branch decoding** – for the least-confident words, decoding is forked
 *    at the weakest token with each strong runner-up and continued greedily
 *    to the word boundary, reusing the encoder output. That yields
 *    whole-word alternatives ("used" → "use") rather than token fragments.
 */
export function createWhisperRunner(tf: any, cfg: WhisperConfig = {}): WhisperRunner {
  const modelId = cfg.model ?? 'onnx-community/whisper-base.en';
  let model: any;
  let processor: any;
  let tokenizer: any;
  let Probe: any;
  let loading: Promise<void> | null = null;
  let chain: Promise<unknown> = Promise.resolve();
  const textCache = new Map<number, string>();

  const tokText = (id: number): string => {
    let t = textCache.get(id);
    if (t === undefined) {
      t = tokenizer.decode([id], { skip_special_tokens: false }) as string;
      textCache.set(id, t);
    }
    return t;
  };

  async function resolveDevice(): Promise<string> {
    const want = cfg.device ?? 'auto';
    if (want !== 'auto') return want;
    const nav: any = typeof navigator !== 'undefined' ? navigator : undefined;
    if (nav?.gpu) {
      try {
        if (await nav.gpu.requestAdapter()) return 'webgpu';
      } catch {}
    }
    return typeof window === 'undefined' && typeof (globalThis as any).importScripts === 'undefined' && typeof process !== 'undefined'
      ? 'cpu'
      : 'wasm';
  }

  async function doLoad(onProgress?: (p: LoadProgress) => void) {
    const env = tf.env;
    const e = cfg.env ?? {};
    if (e.remoteHost) env.remoteHost = e.remoteHost;
    if (e.remotePathTemplate) env.remotePathTemplate = e.remotePathTemplate;
    if (e.localModelPath) env.localModelPath = e.localModelPath;
    if (e.allowRemoteModels !== undefined) env.allowRemoteModels = e.allowRemoteModels;
    if (e.allowLocalModels !== undefined) env.allowLocalModels = e.allowLocalModels;
    if (e.cacheDir) env.cacheDir = e.cacheDir;
    if (e.useBrowserCache !== undefined) env.useBrowserCache = e.useBrowserCache;
    if (e.wasmPaths && env.backends?.onnx?.wasm) env.backends.onnx.wasm.wasmPaths = e.wasmPaths;

    const device = await resolveDevice();
    const dtype = cfg.dtype ?? (device === 'webgpu' ? { encoder_model: 'fp32', decoder_model_merged: 'q4' } : 'q8');

    const files = new Map<string, { loaded: number; total: number }>();
    const progress_callback = (p: any) => {
      if (p?.status === 'progress' && p.file) {
        files.set(p.file, { loaded: p.loaded ?? 0, total: p.total ?? 0 });
        let l = 0;
        let t = 0;
        files.forEach((f) => {
          l += f.loaded;
          t += f.total;
        });
        onProgress?.({ progress: t ? l / t : undefined, file: p.file, status: 'download' });
      } else if (p?.status === 'ready') onProgress?.({ status: 'ready' });
    };

    [processor, tokenizer, model] = await Promise.all([
      tf.AutoProcessor.from_pretrained(modelId, { progress_callback }),
      tf.AutoTokenizer.from_pretrained(modelId, { progress_callback }),
      tf.WhisperForConditionalGeneration.from_pretrained(modelId, { dtype, device, progress_callback }),
    ]);

    Probe = class extends tf.LogitsProcessor {
      steps: StepTop[][] = [];
      constructor(
        private startLen: number,
        private suppressFirst: Set<number>,
      ) {
        super();
      }
      _call(inputIds: bigint[][], logits: any) {
        const row = logits.dims.length > 1 ? logits[0] : logits;
        const d: Float32Array = row.data;
        const first = inputIds[0].length === this.startLen;
        let max = -Infinity;
        for (let i = 0; i < d.length; i++) {
          if (first && this.suppressFirst.has(i)) continue;
          if (d[i] > max) max = d[i];
        }
        let sum = 0;
        for (let i = 0; i < d.length; i++) {
          if (first && this.suppressFirst.has(i)) continue;
          const v = d[i];
          if (v > -Infinity) sum += Math.exp(v - max);
        }
        const floor = max - 4.6; // p >= ~1% of the best
        const top: StepTop[] = [];
        for (let i = 0; i < d.length; i++) {
          if (d[i] >= floor && !(first && this.suppressFirst.has(i))) top.push({ id: i, p: Math.exp(d[i] - max) / sum });
        }
        top.sort((a, b) => b.p - a.p);
        this.steps.push(top.slice(0, 8));
        return logits;
      }
    };
    onProgress?.({ progress: 1, status: 'ready' });

    // Warm-up decode compiles WebGPU shaders so the first utterance isn't slow.
    try {
      await runOnce(new Float32Array(16000), { hints: [] }, true);
    } catch {}
  }

  function ids() {
    const gc = model.generation_config;
    const eot = Array.isArray(gc.eos_token_id) ? gc.eos_token_id[0] : gc.eos_token_id;
    const init: number[] = [gc.decoder_start_token_id];
    if (gc.is_multilingual) {
      const lang = gc.lang_to_id?.[`<|${cfg.language ?? 'en'}|>`];
      if (lang !== undefined) init.push(lang);
      init.push(gc.task_to_id?.transcribe ?? init[0] + 102);
    }
    init.push(gc.no_timestamps_token_id);
    return { gc, eot: eot as number, init, prev: gc.prev_sot_token_id as number | undefined };
  }

  function buildPrefix(req: TranscribeRequest): { prefix: number[]; promptText: string } {
    const { init, prev } = ids();
    const budget = cfg.promptTokens ?? 150;
    if (prev === undefined || budget <= 0) return { prefix: init, promptText: '' };
    const enc = (s: string): number[] => tokenizer.encode(s, { add_special_tokens: false });
    let g: number[] = [];
    let promptText = '';
    if (req.hints.length) {
      // add terms until the glossary budget is used
      const terms: string[] = [];
      for (const h of req.hints) {
        const test = enc(' ' + [...terms, h].join(', ') + '.');
        if (test.length > budget * 0.65) break;
        terms.push(h);
      }
      if (terms.length) {
        promptText = terms.join(', ') + '.';
        g = enc(' ' + promptText);
      }
    }
    let c: number[] = [];
    if (req.context?.trim()) {
      c = enc(' ' + req.context.trim().replace(/\s+/g, ' '));
      c = c.slice(Math.max(0, c.length - (budget - g.length)));
      promptText += ' ' + req.context;
    }
    if (!g.length && !c.length) return { prefix: init, promptText: '' };
    return { prefix: [prev, ...g, ...c, ...init], promptText };
  }

  async function encoderOutputs(inputs: any): Promise<any | null> {
    try {
      const mi = await model._prepare_encoder_decoder_kwargs_for_generation({
        inputs_tensor: inputs.input_features,
        model_inputs: { input_features: inputs.input_features },
        model_input_name: 'input_features',
        generation_config: model.generation_config,
      });
      return mi.encoder_outputs ?? null;
    } catch {
      return null; // older/newer transformers.js: fall back to re-encoding per branch
    }
  }

  async function generate(inputs: any, enc: any, prefix: number[], maxNew: number, probe?: any): Promise<number[]> {
    const lp = new tf.LogitsProcessorList();
    if (probe) lp.push(probe);
    const out = await model.generate({
      ...inputs,
      ...(enc ? { encoder_outputs: enc } : {}),
      decoder_input_ids: prefix,
      logits_processor: lp,
      max_new_tokens: maxNew,
    });
    const seq = (out.sequences ?? out).tolist()[0].map(Number);
    return seq.slice(prefix.length);
  }

  /** Decode several equal-length prefixes in one batched call (one cross-attention setup). */
  async function generateBatch(inputs: any, enc: any, prefixes: number[][], maxNew: number): Promise<number[][]> {
    if (prefixes.length === 1) return [await generate(inputs, enc, prefixes[0], maxNew)];
    let encB: any = null;
    try {
      if (enc) encB = tf.cat(Array(prefixes.length).fill(enc), 0);
    } catch {
      encB = null;
    }
    try {
      const out = await model.generate({
        ...inputs,
        ...(encB ? { encoder_outputs: encB } : {}),
        decoder_input_ids: prefixes,
        max_new_tokens: maxNew,
      });
      const rows: number[][] = (out.sequences ?? out).tolist().map((r: bigint[]) => r.map(Number));
      return rows.map((r, i) => r.slice(prefixes[i].length));
    } finally {
      try {
        encB?.dispose?.();
      } catch {}
    }
  }

  const isPunct = (t: string) => /^[\s\p{P}\p{S}]*$/u.test(t) && /\S/.test(t);
  const normTok = (t: string) => t.trim().toLowerCase();
  const normWord = (t: string) => t.toLowerCase().replace(/[^\p{L}\p{N}]/gu, '');

  async function runOnce(audio: Float32Array, req: TranscribeRequest, warm = false): Promise<EngineResult> {
    const { eot } = ids();
    const gc = model.generation_config;
    const { prefix, promptText } = buildPrefix(req);
    const inputs = await processor(audio);
    const secs = audio.length / 16000;
    const maxNew = Math.max(8, Math.min(440 - prefix.length, Math.ceil(secs * 5) + 16, 220));
    const branch = !req.partial && !warm;
    const enc = branch ? await encoderOutputs(inputs) : null;

    try {
      const probe = new Probe(prefix.length, new Set<number>([...(gc.begin_suppress_tokens ?? []), eot]));
      const gen = await generate(inputs, enc, prefix, warm ? 4 : maxNew, probe);
      if (warm) return { words: [] };

      const toks: GenTok[] = [];
      for (let i = 0; i < gen.length; i++) {
        const id = gen[i];
        if (id >= eot) {
          if (id === eot) break;
          continue;
        }
        const step: StepTop[] = probe.steps[i] ?? [];
        const text = tokText(id);
        const chosen = normTok(text);
        let p = 0;
        for (const s of step) if (s.id === id || (chosen && normTok(tokText(s.id)) === chosen)) p += s.p;
        toks.push({ id, text, p: Math.min(1, p || 0.5), step });
      }
      trimLoops(toks);

      // group into words
      type W = { toks: number[]; text: string };
      const groups: W[] = [];
      toks.forEach((t, i) => {
        const cur = groups[groups.length - 1];
        if (!cur || (t.text.startsWith(' ') && !isPunct(t.text))) groups.push({ toks: [i], text: t.text });
        else {
          cur.toks.push(i);
          cur.text += t.text;
        }
      });

      const words: Word[] = groups.map((g) => {
        const content = g.toks.filter((i) => !isPunct(toks[i].text));
        const conf = content.length ? Math.min(...content.map((i) => toks[i].p)) : 1;
        return { text: g.text.trim(), confidence: conf, alternatives: [] };
      });

      // prompt echo guard: Whisper sometimes reads the glossary back on near-silence
      const heard = normWord(words.map((w) => w.text).join(''));
      if (promptText && heard.length > 8 && normWord(promptText).includes(heard)) return { words: [] };

      if (branch) {
        const below = cfg.branchBelow ?? 0.7;
        const weak = groups
          .map((g, gi) => ({ g, gi }))
          .filter(({ gi }) => words[gi].confidence < below)
          .sort((a, b) => words[a.gi].confidence - words[b.gi].confidence)
          .slice(0, cfg.maxBranches ?? 3);

        for (const { g, gi } of weak) {
          const content = g.toks.filter((i) => !isPunct(toks[i].text));
          if (!content.length) continue;
          const j = content.reduce((a, b) => (toks[b].p < toks[a].p ? b : a));
          const chosen = normTok(toks[j].text);
          const cands = toks[j].step
            .filter((s) => s.id < eot && s.id !== toks[j].id && s.p >= 0.03)
            .filter((s) => normTok(tokText(s.id)) !== chosen && !isPunct(tokText(s.id)))
            .slice(0, 2);
          if (!cands.length) continue;
          const seen = new Set([normWord(words[gi].text)]);
          const genIds = toks.map((t) => t.id);
          const head = genIds.slice(g.toks[0], j);
          const conts = await generateBatch(
            inputs,
            enc,
            cands.map((c) => [...prefix, ...genIds.slice(0, j), c.id]),
            4,
          );
          for (let ci = 0; ci < cands.length; ci++) {
            const c = cands[ci];
            const cont = conts[ci];
            const tail: number[] = [];
            for (const id of cont) {
              if (id >= eot) break;
              const t = tokText(id);
              if (t.startsWith(' ') || isPunct(t)) break;
              tail.push(id);
            }
            const alt = (tokenizer.decode([...head, c.id, ...tail], { skip_special_tokens: true }) as string).trim();
            const k = normWord(alt);
            if (!k || seen.has(k)) continue;
            seen.add(k);
            words[gi].alternatives!.push(alt.replace(/[.,!?;:]+$/, ''));
          }
        }
      }
      return { words };
    } finally {
      try {
        enc?.dispose?.();
      } catch {}
    }
  }

  return {
    load(onProgress) {
      loading ??= doLoad(onProgress).catch((e) => {
        loading = null;
        throw e;
      });
      return loading;
    },
    async transcribe(audio, req) {
      await this.load();
      // one decode at a time per model instance
      const job = chain.then(() => runOnce(audio, req));
      chain = job.catch(() => {});
      return job;
    },
  };
}

/** Cut repetition loops ("the the the the…", repeated phrases) Whisper falls into on noise. */
function trimLoops(toks: { id: number }[]) {
  for (let n = 1; n <= 4; n++) {
    for (let i = 0; i + n * 4 <= toks.length; i++) {
      let reps = 1;
      while (i + n * (reps + 1) <= toks.length) {
        let same = true;
        for (let k = 0; k < n; k++) if (toks[i + k].id !== toks[i + n * reps + k].id) same = false;
        if (!same) break;
        reps++;
      }
      if (reps >= 4) {
        toks.splice(i + n, toks.length);
        return;
      }
    }
  }
}
