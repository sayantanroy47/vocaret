# Parlance

Dictation for chat composers that knows what your harness knows.

A C++ speech-to-text library with a C interface (`native/`), a safe Rust
crate on top (`crates/`), and an audio-reactive mic button
(`packages/mic-button`). This is what a desktop harness embeds.

(An earlier, browser-only TypeScript generation, `@parlance/core`, `react`,
`whisper` and its demo, was removed; it is in the git history before this
change.)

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
| Composer | [packages/composer](packages/composer/README.md) | Binds a `<textarea>` to the engine: live dictation at the caret, voice commands applied to the draft, suggestion underlines with a popover. |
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
  removed and punctuation is tidied. Spoken self-corrections are applied
  ("to Redis, no wait, Postgres" -> "to Postgres", also when the correction
  is its own utterance: the final then replaces the previous one), and spoken
  symbols become characters ("src slash app dot tsx" -> `src/app.tsx`,
  "dash dash watch" -> `--watch`). Spoken punctuation and number formatting
  are opt-in. The verbatim text stays available and removed words are flagged.
- **Noise is dropped.** A short utterance where the model is unsure of every
  word (a breath, a keyboard, a voice in the background) produces no text.
- **Voice commands.** A command spoken as a sentence of its own ("Replace X
  with Y.", "Delete X.", "New line.", "Make that a list.", "Scratch that.",
  "Send it.") is reported on the final instead of dictated; "new line" or
  "bullet point" between sentences format the text. The host applies
  commands to its draft (`packages/composer` does).
- **Suggestions.** Every rewritten word carries what was heard ("readies" for
  Redis, the words a self-correction replaced), for one-click alternatives.
- **A running transcript.** Every event carries the joined, cleaned text of
  the whole take (settled part plus live tail), so a composer can simply
  display it; a pause in mid-sentence does not leave a stray full stop.
- **Streaming on top of an offline model.** Partials within a few hundred
  milliseconds, the final decoded speculatively during the closing silence,
  and a longer wait before cutting when the speaker is mid-sentence. Partials
  decode only the unsettled tail of the utterance on a quarter of the
  threads, so live text costs about half the CPU it did and does not grow
  with sentence length; finals still decode the whole utterance on every
  thread (same accuracy).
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

### Try it: the test bench

```sh
cmake --build native/build          # builds parlance-cli
npm install
npm run demo                        # http://localhost:5181
```

`apps/demo` is a chat composer with the `<parlance-mic>` button and
`@parlance/composer` wired to the real engine: speak (click the mic or
Alt+Space), watch partials stream in, use voice commands, hover underlined
words for suggestions, and see each final with its join kind, command, what
was heard, and per-word flags (vocabulary, unsure, removed). The sidebar holds the harness context
(vocabulary sent before each take), the cleanup switches, and test clips
from `native/tests/samples` played into the live session at real time.

Behind the page, the dev server runs `parlance-cli stream`: one live session
fed framed PCM on stdin, printing events and mic levels as JSON lines (see
the comment above `cmd_stream` in `native/tools/parlance-cli/main.cpp`).
Override the binaries with `PARLANCE_CLI` and `PARLANCE_MODEL`.

### Status

| Platform | State |
|---|---|
| Windows x64 (MSVC) | Built and tested here: native tests, Rust tests, real models. |
| Linux x64 (g++) | Built and tested under WSL, including thread and address sanitizers. Rust crates not run there. |
| macOS | Not built or run yet. [.github/workflows/native.yml](.github/workflows/native.yml) builds all three platforms but has never been executed. |
| GPU | Not a target. CPU only; build options exist but are untested. |
