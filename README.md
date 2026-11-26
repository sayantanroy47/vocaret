# Parlance

Dictation for chat composers that knows what your harness knows.

Most speech-to-text drops a transcript at the caret. Parlance treats speech as
**edits to a draft**: it biases recognition with the harness's own vocabulary,
cleans up how people actually talk, lets the speaker edit by voice, and marks
what it isn't sure about so a correction is one click away.

```
mic ─▶ VAD ─▶ engine ─▶ fillers/stutters ─▶ vocabulary ─▶ self-repair ─▶ commands ─▶ composer
              │ ▲                                                             │
              │ └── hints + draft context (decoder prompt)                    └─ spans: uncertain / vocab / repair
              └── per-word confidence + alternatives
```

## What's different

| | |
|---|---|
| **Two-tier vocabulary biasing** | Terms go into Whisper's decoder prompt (`<|startofprev|>`), so the model itself writes `kubectl` instead of "Qabecl". Anything it still misses is fixed after the fact by phonetic matching against how identifiers are *spoken* ("use state dot ts" → `useState.ts`, "at reviewer" → `@reviewer`). |
| **Confidence-gated rewriting** | A rewrite needs less evidence the less sure the engine was. "the radius of the circle", heard confidently, stays prose; "readies" at 32% becomes `Redis`. Mentions and commands need their sigil to be said. |
| **Real per-word confidence from Whisper** | A logits processor records the softmax at every decoding step (case variants merged), so confidence comes from the model and isn't guessed. |
| **Branch decoding for alternatives** | For the weakest words, decoding is forked at the weakest token with each strong runner-up and finished greedily to the word boundary, batched per word. That gives whole-word alternatives ("used" → "use", "postgres" → "post grass") rather than token fragments. |
| **Spoken self-repair** | "move it to Redis, no wait, actually Postgres" → "move it to Postgres". Strong cues apply directly; weak cues ("actually", "sorry", "I mean") also need a pause and a parallel shape (anchor word, number↔number, name↔name, term↔term), so "it works, actually, pretty well" is left alone. The original stays one click away. |
| **Grounded voice edits** | "replace use state with use reducer" finds `useState` in the draft (nearest before the caret) and writes `useReducer`, matching its case style. If the target isn't there, the sentence is dictated as ordinary text. A sentence counts as a command only if the *whole sentence* is one, so "we should send it after review" is prose. |
| **Underlines that survive editing** | Spans follow the text as the user types; typing inside one removes it. Picking an alternative keeps the old word as an alternative of the new one. |
| **Safe send** | "send it" starts a 1.5 s countdown; "cancel" or Esc stops it. |

## Install

The library is published as a tarball (`npm run pack:lib` → `parlance-0.1.0.tgz`).

```bash
npm i ./parlance-0.1.0.tgz
npm i @huggingface/transformers   # only for the on-device Whisper engine
```

## React

```tsx
import { useMemo, useRef, useState } from 'react';
import { useDictation, DictationOverlay, MicButton } from 'parlance/react';
import { whisperEngine } from 'parlance/whisper';

export function Composer({ onSend, openFiles, agents }) {
  const ref = useRef<HTMLTextAreaElement>(null);
  const [draft, setDraft] = useState('');
  const engine = useMemo(() => whisperEngine(), []);          // create once

  const dictation = useDictation({
    target: ref,
    engine,
    // Re-read on every utterance, so it can be live harness state.
    vocabulary: () => [
      ...openFiles.map((f) => ({ term: f.name, kind: 'file' as const })),
      ...agents.map((a) => ({ term: `@${a.name}`, kind: 'mention' as const })),
      { term: 'kubectl', spoken: ['kube control', 'kube cuddle'] },
    ],
    onSubmit: () => onSend(draft),
    hotkeys: { hold: 'Alt+Space', toggle: 'Mod+Shift+Space' },
  });

  return (
    <div>
      <textarea ref={ref} value={draft} onChange={(e) => setDraft(e.target.value)} />
      <MicButton dictation={dictation} />
      <DictationOverlay dictation={dictation} />
    </div>
  );
}
```

Controlled React textareas work as they are. Edits go through
`execCommand('insertText')`, so `onChange` fires and the browser's own undo
(Ctrl+Z) still works.

### Rich editors (Lexical, ProseMirror, TipTap, Monaco…)

Pass a `ComposerAdapter` as `target` instead of a ref. It is the only contract Parlance needs:

```ts
interface ComposerAdapter {
  getText(): string;                                  // plain text of the draft
  getSelection(): { start: number; end: number };     // plain-text offsets
  replace(start: number, end: number, text: string): void;  // use your editor's transaction
  subscribe(onChange: () => void): () => void;
  getRangeRects?(start: number, end: number): DOMRect[];    // for underlines
  getClientRect?(): DOMRect;
  setSelection?(start: number, end: number): void;
  element?: HTMLElement;
}
```

`textareaAdapter` and `contentEditableAdapter` in `src/adapters/` are reference implementations.

## Engines

| Engine | Audio leaves device? | Confidence | Notes |
|---|---|---|---|
| `whisperEngine()` | No | Real (logit probe + branch decoding) | WebGPU when available, WASM otherwise. Runs in a Web Worker. |
| `httpEngine({ url })` | To *your* endpoint | Whatever your server returns | Posts WAV + `hints` + `context` as multipart. Accepts `{words}`, n-best `{alternatives}`, or `{text}`. |
| `webSpeechEngine()` | Browser-dependent (Chrome → Google) | n-best aligned into per-word confidence | Fallback / prototyping. |
| your own | — | — | Implement `BatchEngine` or `StreamEngine` (see `src/types.ts`). |

### Locked-down networks

By default, model weights come from Hugging Face and the onnxruntime `.wasm` from a CDN. To self-host:

```ts
whisperEngine({
  model: 'whisper-base.en',
  env: {
    allowRemoteModels: false,
    localModelPath: '/models/',          // or remoteHost: 'https://artifacts.corp/hf/'
    wasmPaths: '/ort/',                  // copy node_modules/onnxruntime-web/dist/*.wasm here
  },
});
```

The overlay uses only inline styles and the Web Animations API: no `<style>`
tags, no `data:` URIs, no `eval`. The audio worklet loads from a `blob:` URL
and falls back to `ScriptProcessor` if your CSP blocks that.

If your bundler can't resolve the worker URL inside the package, construct it yourself:

```ts
whisperEngine({ worker: () => new Worker(new URL('parlance/whisper/worker', import.meta.url), { type: 'module' }) });
```

## Voice commands

A sentence is a command only when the whole sentence is one.

| Say | Does |
|---|---|
| scratch that · delete that · never mind | undo Parlance's last insert/edit (inside one utterance: drop the previous sentence) |
| replace *X* with *Y* · change *X* to *Y* | grounded edit; dictated as text if *X* isn't in the draft |
| delete *X* · delete the last word/sentence | grounded delete |
| new line · new paragraph | line breaks |
| make that a list · make that a numbered list | turn the last dictation into `- items` / `1. items` |
| send it · submit | `onSubmit` after a 1.5 s cancellable countdown |
| cancel · wait (during the countdown) | stop the send |
| stop listening | stop |
| literally *…* | dictate the words, never run them as a command |

Set `commands: { prefix: 'parlance' }` to require a wake word, or turn groups off with `submit: false`, `edit: false`, `format: false`.

## Headless use

```ts
import { processUtterance, compileVocab, wordsFromMarkup } from 'parlance';

const plan = processUtterance(wordsFromMarkup("move it to readies~0.3, no wait, actually postgres."), {
  vocabulary: compileVocab(['Redis', 'Postgres']),
});
// plan.actions → [{ type: 'insert', text: 'move it to Postgres.', spans: [...] }]
// plan.trace   → what each stage did (useful for audit logs)
```

The pipeline is pure and synchronous, so it can run on a server as well.

## Development

```bash
npm test                    # pipeline + session tests (vitest)
npm run build               # dist/ via tsup
npm run test:whisper -- a.wav b.wav   # real Whisper + pipeline in Node (downloads ~77 MB once)
npm run demo                # demo app on :5178, consuming dist/
```
