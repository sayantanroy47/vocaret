# Parlance

Dictation for chat composers that knows what your harness knows.

This repository holds two generations:

- **The native engine** (`native/`, `crates/`, `packages/mic-button`): a C++
  speech-to-text library with a C interface, a safe Rust crate on top, and an
  audio-reactive mic button. This is what a desktop harness embeds. Start here.
- **The web packages** (`packages/core`, `packages/react`, `packages/whisper`,
  `apps/demo`): the first generation, TypeScript in the browser. Documented
  from [Web packages](#web-packages-first-generation) down.

## Native engine

The host captures audio and pushes PCM; the engine returns partial text while
the user speaks and final text at each pause. It never opens an audio device,
starts no async runtime, and never blocks the caller on inference.

```
your capture ─▶ push_audio ─▶ [ resample ─▶ VAD ─▶ decode workers ─▶ stabiliser ] ─▶ events
                                              ▲                                       │
                     vocabulary + context ────┘          SpeechStart / Partial / Final / Finished
```

| Part | Where | What |
|---|---|---|
| C++ core, C ABI | [native/](native/README.md), header [parlance.h](native/include/parlance.h) | Engine, sessions, VAD, streaming, vocabulary biasing. Statically linked. |
| Rust | [crates/parlance](crates/parlance/README.md), `crates/parlance-sys` | Safe API, serde types, typed errors, runtime-agnostic `Stream`. Bindings are pregenerated. |
| Mic button | [packages/mic-button](packages/mic-button/README.md) | `<parlance-mic>` web component: a pill that opens while recording, six visualisations, seven presets, every visual property configurable. Driven by the engine's state and level. |
| Integration guide | [INTEGRATION.md](INTEGRATION.md) | How to embed the engine, the model and the mic button in a host application. |
| Model | [models/README.md](models/README.md) | The one recommended model file, its sources, hashes and licence for mirroring, and what else was tested. |
| Benchmark | `bench/`, results in `bench/out/report.md` | English, German, language-switch and mixed-vocabulary sets. |

### What it does

- **One model, chosen by measurement.** Parakeet Ultra (Moondream's
  post-training of NVIDIA Parakeet TDT 0.6B v3, CC-BY-4.0), one 573 MB file,
  CPU only. See [models/README.md](models/README.md) for the file, how it is
  produced and everything else that was tested. Whisper models still load
  (the engine picks the backend from the file) but are not the product.
- **English, German, and switching between them.** A session takes an
  allow-list such as `en,de`; each utterance reports its language.
- **Vocabulary biasing.** Terms from the harness (file names, identifiers,
  product words) steer the decoder, which keeps two candidates alive where a
  term could occur; a spelling pass fixes near misses, and the words are
  flagged in the output.
- **Cleaned text.** Fillers ("uh", "um", "äh"), stutters and repeats are
  removed and punctuation is tidied; spoken self-corrections ("no wait, ..."),
  spoken punctuation and number formatting are opt-in. The verbatim text
  stays available and removed words are flagged.
- **A running transcript.** Every event carries the joined, cleaned text of
  the whole take (settled part plus live tail), so a composer can simply
  display it; a pause in mid-sentence does not leave a stray full stop.
- **Streaming on top of an offline model.** Partials within a few hundred
  milliseconds, the final decoded speculatively during the closing silence,
  and a longer wait before cutting when the speaker is mid-sentence.
- **No extra files.** The voice-activity model is compiled into the library.
- **Sessions** can be finished, reset or cancelled; events are pulled, with an
  optional wake-up hook. Every call is safe from any thread.
- **Bounded memory and threads.** Compute threads, parallel decodes, session
  count, buffered audio and queued events are all capped by configuration; an
  optional byte budget covers model weights and decode state.
- **Typed errors, no aborts across the boundary.** Every call returns a status
  code; nothing throws or panics into the host.

### Use from Rust

```rust
use parlance::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};

let engine = Engine::new(EngineConfig::default())?;
let model = engine.load_model(&ModelConfig::new("stt", "models/ggml-parakeet-ultra-q6_k.bin"))?;

let mut cfg = SessionConfig::new(model.id());
cfg.input_sample_rate = 48_000;
cfg.languages = vec!["en".into(), "de".into()];
cfg.context.vocabulary = vec!["kubectl".into(), "useEffect".into()];
let session = engine.open_session(&cfg)?;

session.push_audio(&samples)?;          // from your capture callback; copies and returns
session.finish()?;
for event in session.blocking_events() { // or session.events(): a Stream for any executor
    match event {
        // The whole take so far: settled text, then the live tail.
        Event::Partial(p) => println!("{}[{}]", p.transcript_stable(), p.transcript_unstable()),
        Event::Final(t) => println!("{}", t.transcript),
        _ => {}
    }
}
```

Linking: point `PARLANCE_LIB_DIR` at a prebuilt install tree (recommended; one
per platform from your artifact store), or let the `vendored` feature build
`native/` with CMake. Details in [crates/parlance](crates/parlance/README.md).

### Build and test

```sh
cmake -S native -B native/build -DCMAKE_BUILD_TYPE=Release
cmake --build native/build
ctest --test-dir native/build --output-on-failure
cmake --install native/build --prefix native/dist
PARLANCE_LIB_DIR=$PWD/native/dist cargo test --workspace
```

On Windows run these through `.tools\dev.cmd` (MSVC environment). whisper.cpp
is fetched by CMake at a pinned commit, or taken from `-DPARLANCE_WHISPER_DIR`.

### Status

| Platform | State |
|---|---|
| Windows x64 (MSVC) | Built and tested here: native tests, Rust tests, real models. |
| Linux x64 (g++) | Built and tested under WSL, including thread and address sanitizers. Rust crates not run there. |
| macOS | Not built or run yet. [.github/workflows/native.yml](.github/workflows/native.yml) builds all three platforms but has never been executed. |
| GPU | Not a target. CPU only; build options exist but are untested. |

## Web packages (first generation)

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

## Packages

| Package | What | Peer deps |
|---|---|---|
| `@parlance/core` | Session, pipeline, composer adapters, audio capture, VAD, HTTP and Web Speech engines | — |
| `@parlance/react` | `useDictation`, `DictationOverlay`, `MicButton` | `@parlance/core`, `react` |
| `@parlance/whisper` | On-device Whisper engine (Web Worker, WebGPU/WASM) | `@parlance/core`, `@huggingface/transformers` |

## Install

`npm run pack` builds the packages and writes tarballs to `artifacts/`:

```bash
npm i ./parlance-core-0.1.0.tgz ./parlance-react-0.1.0.tgz ./parlance-whisper-0.1.0.tgz
npm i @huggingface/transformers   # only for @parlance/whisper
```

## React

```tsx
import { useMemo, useRef, useState } from 'react';
import { useDictation, DictationOverlay, MicButton } from '@parlance/react';
import { whisperEngine } from '@parlance/whisper';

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
whisperEngine({ worker: () => new Worker(new URL('@parlance/whisper/worker', import.meta.url), { type: 'module' }) });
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
import { processUtterance, compileVocab, wordsFromMarkup } from '@parlance/core';

const plan = processUtterance(wordsFromMarkup("move it to readies~0.3, no wait, actually postgres."), {
  vocabulary: compileVocab(['Redis', 'Postgres']),
});
// plan.actions → [{ type: 'insert', text: 'move it to Postgres.', spans: [...] }]
// plan.trace   → what each stage did (useful for audit logs)
```

The pipeline is pure and synchronous, so it can run on a server as well.

## Development

npm workspaces monorepo:

```
packages/core      @parlance/core      (tests live here)
packages/react     @parlance/react
packages/whisper   @parlance/whisper   (+ scripts/whisper-node-test.mjs)
apps/demo          @parlance/demo      (Vite app)
```

Each package exports a `source` condition pointing at `src/`. TypeScript
(`customConditions`), Vitest and the demo's Vite config resolve sibling
packages to source, so nothing needs building during development. The
published `dist/` is only used by consumers.

```bash
npm install
npm test                    # all workspace tests
npm run typecheck           # every package + the demo
npm run build               # core first, then react + whisper
npm run demo                # demo on :5178, hot-reloads edits in packages/*
npm run pack                # build + tarballs into artifacts/
npm run test:whisper -- path/to/a.wav   # real Whisper + pipeline in Node (downloads ~77 MB once)
```
