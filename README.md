# Vocaret

Dictation for chat composers. Your application captures the microphone and
pushes audio in; Vocaret returns live text while the user speaks and cleaned
text at each pause. It runs on the CPU, on the user's machine, with one model
file (Parakeet).

It is a C++ library with a C interface, and on top of it:

| You are building | Use | Start here |
|---|---|---|
| An Electron app or a Node service | [`@vocaret/node`](packages/node/README.md) | [Node and Electron](#node-and-electron) |
| A Rust or Tauri app | the [`vocaret`](crates/vocaret/README.md) crate | [Rust](#rust) |
| Anything else with a C FFI (C, C++, Swift, C#) | [`vocaret.h`](native/include/vocaret.h) and a prebuilt library | [INTEGRATION.md](INTEGRATION.md#c-and-c) |
| The composer UI in a web view | [`@vocaret/composer`](packages/composer/README.md), [`@vocaret/mic-button`](packages/mic-button/README.md) | [Web UI](#web-ui) |

[INTEGRATION.md](INTEGRATION.md) is the full guide: getting the library and
the model, wiring audio in and text out, push-to-talk, voice commands, errors.

## Try it

```sh
git clone https://github.com/sayantanroy47/vocaret && cd vocaret
npm install
npm run setup        # downloads the prebuilt engine (5 MB) and a Parakeet model (415 MB)
npm run playground   # http://localhost:5181
```

No compiler is needed: `setup` takes the engine from the latest
[release](https://github.com/sayantanroy47/vocaret/releases) and checks every
download against its SHA-256. It skips whatever is already there, so a local
build of `native/` or a model in `models/` is used instead. If you skip it,
the playground offers the same download with a button.

The playground is a chat composer wired to the real engine. Click the mic and
talk, or play the recorded test clips if you have no microphone. It shows the
live text, the voice commands being applied, every event the engine sends
with its timings, and per-word details (vocabulary hits, unsure words, removed
fillers). In the side panel:

- **Model**: Parakeet is used when there is one. Other model files in
  `models/` (other Parakeet quantisations, Whisper) are listed after it for
  comparison.
- **Microphone**, and **hands-free or push-to-talk** (hold Ctrl+Space).
- **Languages**, each **cleanup rule**, and the **vocabulary**.
- **Test audio**: recorded clips for corrections, spoken symbols and each
  voice command, or your own file.
- **The same settings in code**, for Node and for Rust.
- **Events**: every event with its timings; "copy JSON" gives you the take as
  the engine sent it, for a bug report or a test.

Esc cancels a take and removes what it dictated.

## Node and Electron

```sh
npm install @vocaret/node
npx @vocaret/node install      # the engine for this machine (5 MB) and a Parakeet model (415 MB)
```

```ts
import { Engine } from '@vocaret/node';

const engine = new Engine({
  languages: ['en', 'de'],
  vocabulary: ['kubectl', 'useEffect'],           // terms your app knows
});

engine.on('event', (e) => {
  if (e.kind === 'partial' || e.kind === 'final') show(e.transcript);  // the whole take so far
});
await engine.start();

engine.pushAudio(pcm);   // Int16Array or Float32Array, mono, from your capture
engine.finish();         // the user stopped: the last final arrives, then `finished`
```

`Engine` finds what `install` downloaded. In an application, call
`await install({ dir })` at start instead of the command: it downloads once,
checks the SHA-256 of everything, and returns the paths. Or pass `cli` and
`model` yourself.

`@vocaret/node` runs the prebuilt `vocaret-cli` as a child process, so there
is no native addon to rebuild for each Electron version. Details:
[packages/node](packages/node/README.md).

## Rust

```toml
[dependencies]
vocaret = "1.1"
```

```rust
use vocaret::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};

let engine = Engine::new(EngineConfig::default())?;
let model = engine.load_model(&ModelConfig::new("stt", "ggml-parakeet-ultra-q6_k.bin"))?;

let config = SessionConfig::new(model.id())
    .with_sample_rate(48_000)                  // whatever your device delivers
    .with_languages(["en", "de"])
    .with_vocabulary(["kubectl", "useEffect"]);
let session = engine.open_session(&config)?;

session.push_audio(&samples)?;                 // from your capture callback; copies and returns
session.finish()?;                             // the user stopped
for event in session.blocking_events() {       // or session.events(): a Stream for any executor
    match event {
        // The whole take so far: settled text, then the live tail.
        Event::Partial(p) => println!("{}[{}]", p.transcript_stable(), p.transcript_unstable()),
        Event::Final(t) => println!("{}", t.transcript),
        _ => {}
    }
}
```

Point `VOCARET_LIB_DIR` at an unpacked release archive and nothing native is
compiled; without it the crate builds the library itself with CMake. Details:
[crates/vocaret](crates/vocaret/README.md).

## Web UI

Two packages for the composer itself. Both have zero runtime dependencies and
ship ESM with TypeScript types. They contain no speech engine: they render
what the engine sends.

```sh
npm install @vocaret/mic-button @vocaret/composer
```

```ts
import '@vocaret/mic-button/define';            // registers <vocaret-mic>
import { Composer } from '@vocaret/composer';

const mic = document.querySelector('vocaret-mic')!;
const composer = new Composer(document.querySelector('textarea')!, {
  vocabulary: () => appTerms,       // for suggestions on unsure words
  onSend: () => submit(),           // "Send it."
});

// `dictation` is your link to the engine: IPC to @vocaret/node in Electron,
// a Tauri command, a WebSocket.
mic.addEventListener('toggle', (e) => {
  if (e.detail.on) {
    composer.startTake();           // dictation goes in at the caret
    dictation.start();
  } else {
    dictation.stop();
  }
});
dictation.onEvent = (e) => {
  composer.handle(e);               // live text, voice commands, underlines
  if (e.kind === 'finished' || e.kind === 'cancelled') mic.state = 'idle';
};
dictation.onLevel = (l) => {
  mic.setLevel(l);                  // rms, peak, speechProb, bands
  if (l.state !== 'finished' && l.state !== 'cancelled') mic.state = l.state;
};
```

[apps/playground](apps/playground) is this, complete, in two files:
`engine.ts` (the Node side) and `src/main.ts` (the page).

## What the engine does

- **Live text, then final text.** Partial results within a few hundred
  milliseconds of speech starting; the final for an utterance about 0.04 s
  after its closing pause is confirmed (8 cores; 0.13 s on 4 threads).
- **A running transcript.** Every event carries the joined, cleaned text of
  the whole take, so a composer can display it as it is. A pause in the
  middle of a sentence does not leave a stray full stop.
- **Vocabulary from your application.** File names, identifiers and product
  words steer the decoder and fix near misses. On developer sentences mixing
  German and English this cut the error rate from 19.3% to 9.9%.
- **Cleaned text.** Fillers, stutters and repeats are removed. Spoken
  self-corrections are applied ("to Redis, no wait, Postgres" becomes "to
  Postgres"), and spoken symbols become characters ("src slash app dot tsx"
  becomes `src/app.tsx`). The verbatim text stays available, and each rule
  can be turned off.
- **Voice commands.** "Replace X with Y.", "Delete X.", "New line.", "Make
  that a list.", "Scratch that." and "Send it." are reported as commands
  instead of dictated; `@vocaret/composer` applies them to a textarea.
- **Hands-free or push-to-talk.** Pauses end an utterance, with a longer wait
  while the speaker is mid-sentence. Or turn that off and end the utterance
  yourself when the key is released (`flush`).
- **English, German, and switching between them.** A session takes the
  languages its user speaks; each utterance reports its language. The model
  covers 25 European languages; English and German are the measured ones.
- **Noise is dropped.** A breath, a keyboard or a voice in the background
  produces no text.
- **Bounded resources.** Threads, parallel decodes, buffered audio and queued
  events are capped by configuration; an optional memory budget covers the
  model. No call blocks on inference, and every call is safe from any thread.
- **No extra files.** The voice-activity model is compiled into the library.

Behaviour in detail: [native/README.md](native/README.md). How it was
measured: [native/MEASUREMENTS.md](native/MEASUREMENTS.md).

## The model

The recommended model is **Parakeet Ultra q6_k**: one 573 MB file, CPU only,
about 660 MB of memory while loaded, CC-BY-4.0 (attribution required).
[models/README.md](models/README.md) has its checksum, how to produce it, the
attribution text, and everything else that was tested.

`npm run setup` and `npx @vocaret/node install` download Parakeet TDT 0.6B
v3 instead, the public model Ultra is trained from: the same size class and speed, and about one point
of English word error rate less accurate in the tests here. It is fine for
trying things out. Whisper models also load (the engine picks the backend
from the file); the one that matches Parakeet's accuracy, large-v3-turbo, is
five to seven times slower.

No model is in this repository, in a package, in a crate or in a release
archive. You host and ship the model file yourself.

## Platforms

| Platform | State |
|---|---|
| Windows x64 | Built and tested, including with real models. |
| Linux x64 | Built and tested in CI, including thread and address sanitizers. |
| macOS arm64 and x64 | Built and tested in CI with the test backend. Not yet run with a real model. |
| GPU | Not a target. CPU only. |

Prebuilt libraries for all of these are attached to each
[release](https://github.com/sayantanroy47/vocaret/releases). The x86-64
"dispatch" archives start on any CPU and pick an AVX2 or SSE4.2 engine at run
time; the "avx2" archives are a single static library set for machines known
to have AVX2. See [native/README.md](native/README.md#run-time-simd-dispatch).

## Building from source

Requirements: CMake, Ninja, a C++17 compiler (MSVC, GCC or Clang); a stable
Rust toolchain for `crates/`; Node.js 22 for the packages.

```sh
cmake -S native -B native/build -DCMAKE_BUILD_TYPE=Release
cmake --build native/build
ctest --test-dir native/build --output-on-failure
cmake --install native/build --prefix native/dist
VOCARET_LIB_DIR=$PWD/native/dist cargo test --workspace
```

On Windows run these in an MSVC developer prompt. The build fetches
whisper.cpp at a pinned commit (the Parakeet runtime builds on its ggml), or
takes it from `-DVOCARET_WHISPER_DIR`.

```sh
npm ci              # every workspace
npm run check       # typecheck, test and build in one go; or one at a time:
npm run typecheck
npm test            # vitest; the @vocaret/node tests use native/build/vocaret-cli when it exists
npm run build       # the three packages
```

## Releasing

Everything is released together under one version, from one tag. Keep the
notes for the next version under `## Unreleased` in
[CHANGELOG.md](CHANGELOG.md) as you go. Then, on an up-to-date `main` with
nothing uncommitted:

```sh
npm run release -- 1.3.0 --push
```

That writes the version to every manifest, turns `## Unreleased` into
`## 1.3.0 (date)`, commits, tags `v1.3.0` and pushes both. Without `--push`
it stops after the tag and prints the push command, so you can look first.

The tag starts [.github/workflows/release.yml](.github/workflows/release.yml).
It checks the versions, builds and tests the native library on six platforms,
tests and builds the npm packages, and then publishes: a GitHub release with
the archives and `SHA256SUMS`, the crates, and the npm packages. Before
anything goes to npm it downloads the new release through `@vocaret/node` on
Windows, Linux and macOS and runs the engine once, so a broken archive stops
the release there. A version already on a registry is skipped, so running the
workflow again after a failure finishes what is missing. To rehearse without
publishing, start the workflow from the Actions tab with "publish" off.

The npm packages take one more step, by hand. The workflow stages them
(`npm stage publish`): they are uploaded but not public. Approve them with
two-factor authentication on npmjs.com (your account, Staged Packages), or
from a terminal:

```sh
npm stage list                  # the staged versions and their ids
npm stage approve <stage-id>    # asks for the one-time password
```

Secrets, set once, as repository secrets or in the `npm` environment (both
publishing jobs run in it):

- `NPM_TOKEN`: an npm granular access token with read and write access to
  the `@vocaret` packages. It does not need to bypass two-factor
  authentication, because staging never asks for a one-time password. (Or
  configure npm trusted publishing for the three packages and leave the
  secret unset.)
- `CARGO_REGISTRY_TOKEN`: a crates.io token with the publish scope. Without
  it the crates step is skipped with a warning.

## License

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE).

The native library is statically linked with whisper.cpp/ggml, a Parakeet
runtime vendored from whisper.cpp, and the Silero VAD model, all MIT:
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists them, and it is
installed with the library (`share/licenses/vocaret/`). Ship it with any
binary that contains the library. Speech model weights are licensed
separately by their authors.
