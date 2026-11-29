# Vocaret

Dictation for chat composers that knows what your harness knows.

A C++ speech-to-text library with a C interface (`native/`), a safe Rust
crate on top (`crates/`), a textarea binding (`packages/composer`) and an
audio-reactive mic button (`packages/mic-button`). This is what a desktop
harness embeds.

The project was called Parlance until the first release: that name was taken
on npm. Every identifier follows the new name (`vocaret_*` in C, the
`vocaret` crates, `@vocaret/*` on npm, `<vocaret-mic>`, `VOCARET_*`
environment variables, `vocaret-cli`) and so does the GitHub repository.

(An earlier, browser-only TypeScript generation, `@parlance/core`, `react`,
`whisper` and its demo, was removed; it is in the git history.)

## Install and use

Two npm packages carry the web side of the engine. Both have zero runtime
dependencies and ship ESM with TypeScript types.

| Package | What it does |
|---|---|
| [@vocaret/mic-button](packages/mic-button/README.md) | `<vocaret-mic>` web component: the mic button, with audio-reactive visuals and presets. |
| [@vocaret/composer](packages/composer/README.md) | Binds a `<textarea>` to the engine's events: live dictation at the caret, voice commands, suggestion underlines. |

```sh
npm install @vocaret/mic-button @vocaret/composer
```

The npm packages do not contain the speech engine. The engine is the native
library (`native/`) plus one model file. Your application loads it, pushes
microphone audio into it, and passes its events, state and level to these
packages. [INTEGRATION.md](INTEGRATION.md) describes that wiring.

### Quick start

```ts
import '@vocaret/mic-button/define';            // registers <vocaret-mic>
import { Composer } from '@vocaret/composer';

const mic = document.querySelector('vocaret-mic')!;
const textarea = document.querySelector('textarea')!;

const composer = new Composer(textarea, {
  vocabulary: () => harnessTerms,   // terms from your app, for suggestions
  onSend: () => submit(),           // "Send it."
});

// `toggle` fires on every click; `detail.on` says whether the click asks to start.
mic.addEventListener('toggle', (e) => {
  if (e.detail.on) {
    composer.startTake();   // before audio starts: dictation goes at the caret
    engine.start();
  } else {
    engine.stop();          // the rest of the take still arrives through handle()
  }
});
engine.onEvent = (e) => composer.handle(e);   // `engine` is your binding to the native engine
engine.onState = (s) => (mic.state = s);
engine.onLevel = (lvl) => mic.setLevel(lvl);
```

The package READMEs have the full option lists:
[mic button](packages/mic-button/README.md) (presets, visuals, theming, React)
and [composer](packages/composer/README.md) (voice commands, suggestions).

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
| C++ core, C ABI | [native/](native/README.md), header [vocaret.h](native/include/vocaret.h) | Engine, sessions, VAD, streaming, vocabulary biasing. Statically linked. |
| Rust | [crates/vocaret](crates/vocaret/README.md), `crates/vocaret-sys` | Safe API, serde types, typed errors, runtime-agnostic `Stream`. Bindings are pregenerated. |
| Composer | [packages/composer](packages/composer/README.md) | Binds a `<textarea>` to the engine: live dictation at the caret, voice commands applied to the draft, suggestion underlines with a popover. |
| Mic button | [packages/mic-button](packages/mic-button/README.md) | `<vocaret-mic>` web component: a pill that opens while recording, six visualisations, seven presets, every visual property configurable. Driven by the engine's state and level. |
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
use vocaret::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};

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

Linking: point `VOCARET_LIB_DIR` at a prebuilt install tree (recommended; one
per platform from your artifact store), or let the `vendored` feature build
`native/` with CMake. Details in [crates/vocaret](crates/vocaret/README.md).

### Build and test

```sh
cmake -S native -B native/build -DCMAKE_BUILD_TYPE=Release
cmake --build native/build
ctest --test-dir native/build --output-on-failure
cmake --install native/build --prefix native/dist
VOCARET_LIB_DIR=$PWD/native/dist cargo test --workspace
```

On Windows run these through `.tools\dev.cmd` (MSVC environment). whisper.cpp
is fetched by CMake at a pinned commit, or taken from `-DVOCARET_WHISPER_DIR`.

### Try it: the test bench

```sh
cmake --build native/build          # builds vocaret-cli
npm install
npm run demo                        # http://localhost:5181
```

`apps/demo` is a chat composer with the `<vocaret-mic>` button and
`@vocaret/composer` wired to the real engine: speak (click the mic or
Alt+Space), watch partials stream in, use voice commands, hover underlined
words for suggestions, and see each final with its join kind, command, what
was heard, and per-word flags (vocabulary, unsure, removed). The sidebar holds the harness context
(vocabulary sent before each take), the cleanup switches, and test clips
from `native/tests/samples` played into the live session at real time.

Behind the page, the dev server runs `vocaret-cli stream`: one live session
fed framed PCM on stdin, printing events and mic levels as JSON lines (see
the comment above `cmd_stream` in `native/tools/vocaret-cli/main.cpp`).
Override the binaries with `VOCARET_CLI` and `VOCARET_MODEL`.

### Status

| Platform | State |
|---|---|
| Windows x64 (MSVC) | Built and tested here: native tests, Rust tests, real models. |
| Linux x64 (g++) | Built and tested under WSL and in CI, including thread and address sanitizers and the Rust crates. |
| macOS arm64 and x64 | Built and tested in CI ([.github/workflows/native.yml](.github/workflows/native.yml)): native tests on the FakeBackend, the install tree, the plain-C link check and the Rust crates, with Metal and CPU-only on arm64. Not yet run with a real model, and never on a developer machine. |
| GPU | Not a target. CPU only; build options exist but are untested. |

## Development

Requirements: Node.js 22 and npm 10 (the versions CI uses). For the native
engine you also need CMake, Ninja, a C++17 compiler (MSVC, GCC or Clang) and,
for `crates/`, a stable Rust toolchain.

```sh
npm ci              # install every workspace
npm run build       # build @vocaret/mic-button and @vocaret/composer (tsup)
npm run typecheck   # tsc in each workspace
npm test            # vitest in each workspace (the DOM tests run in jsdom)
npm run demo        # test bench at http://localhost:5181 (needs vocaret-cli, see below)
```

Build and test the native engine with the commands under
[Build and test](#build-and-test). On Windows, run them through
`.tools\dev.cmd` so the MSVC environment is set up.

## Releasing to npm

Releases are manual. The workflow
[.github/workflows/npm-release.yml](.github/workflows/npm-release.yml) runs
only when started from the Actions tab; nothing is published on push. The
native engine is not published to npm.

1. Bump `version` in `packages/mic-button/package.json` or
   `packages/composer/package.json` (or both) and merge to `main`. npm never
   accepts a version twice, and the workflow refuses one that already exists.
2. Open **Actions → npm release → Run workflow**. Pick `package` (`both`,
   `mic-button` or `composer`) and leave **dry_run** on. The run typechecks,
   tests and builds, lists each tarball's contents and runs
   `npm publish --dry-run`. Nothing is uploaded.
3. Read the log. To publish, run the workflow again with **dry_run** off. The
   packages are published with npm provenance.

One-time setup: a repository secret `NPM_TOKEN` (an npm automation token with
publish rights for the `@vocaret` scope). Optionally, a GitHub environment
named `npm` with required reviewers, so a person approves each publish.

If `both` publishes one package and then fails on the other, run the workflow
again for the package that is missing. The one already on npm is refused.

## Releasing the native library

The engine is distributed as a prebuilt **install tree** per platform: the
static libraries, `include/vocaret.h`, `lib/vocaret-link.txt` (what to
link), `bin/vocaret-cli` and the licence texts. A Rust host points
`VOCARET_LIB_DIR` at it; a C or C++ host links what the manifest names.

The workflow [.github/workflows/native-release.yml](.github/workflows/native-release.yml)
builds the trees for Windows, Linux and macOS and attaches the archives, with
`SHA256SUMS`, to a draft GitHub release. It is manual (Actions → native
release → Run workflow, with the version from `native/CMakeLists.txt`); with
`create_release` off it builds and tests the archives without creating a
release. Publishing the draft is a separate step and creates the tag. The
archives of each release are on the
[releases page](https://github.com/sayantanroy47/vocaret/releases). Locally,
`cmake --install native/build --prefix <dir>` produces the same tree.

x86-64 archives come in two kinds. The **dispatch** archive holds a small
loader to link and two engine libraries to ship (AVX2 and SSE4.2); it picks
one from the CPU at run time, so it starts on every x86-64 machine. The
**avx2** archive is one set of static libraries for machines known to have
AVX2; on any other CPU `vocaret_engine_create` returns
`VOCARET_ERR_UNSUPPORTED` and names the missing instruction sets. See
[native/README.md](native/README.md#run-time-simd-dispatch).

### What is never in a release

No speech model is in this repository, in an npm package, in a crate or in a
native archive. `.gitignore` keeps model files out,
[.github/workflows/repo-guard.yml](.github/workflows/repo-guard.yml) fails a
push that contains one, and the native release job refuses an install tree
with one. The engine loads a model file that you host and ship yourself;
[models/README.md](models/README.md) names the recommended one, how to
produce it, its checksum and the attribution its licence requires. A file
that was cut short in transit is refused at load (`VOCARET_ERR_MODEL_INVALID`)
instead of running on partial weights; verify the SHA-256 after a download
anyway.

### Rust crates

`vocaret` and `vocaret-sys` build against an install tree
(`VOCARET_LIB_DIR`) or build `native/` themselves (feature `vendored`). To
package them for a registry, the native sources have to be inside the crate:

```sh
sh crates/vocaret-sys/scripts/package-native.sh           # copy native/ into the crate
cargo package -p vocaret-sys --allow-dirty                # then vocaret; publish vocaret-sys first
sh crates/vocaret-sys/scripts/package-native.sh --clean   # remove the copy again
```

A crate built this way still fetches whisper.cpp at its pinned commit when it
compiles (git and network), unless `VOCARET_WHISPER_DIR` or
`VOCARET_LIB_DIR` is set. Neither crate has been published.

## License

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).

The native library is statically linked with whisper.cpp/ggml, a Parakeet
runtime vendored from whisper.cpp, and the Silero VAD model, all MIT:
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists them, and it is
installed with the library (`share/licenses/vocaret/`). Ship it with any
binary that contains the library. Speech model weights are licensed
separately by their authors.
