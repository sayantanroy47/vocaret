# Integrating Vocaret into a host application

This guide is for the team embedding dictation into a chat composer. It covers
the three pieces you integrate and how they connect:

1. **The engine**: a native library with a C interface. Use it from Rust
   (the `vocaret` crate), from Node or Electron (`@vocaret/node`), or from
   anything that can call C.
2. **The model**: one file, `ggml-parakeet-ultra-q6_k.bin`.
3. **The UI**, optional: `<vocaret-mic>`, a mic button that shows state and
   level, and `@vocaret/composer`, which puts the text into a `<textarea>`.
   The engine does not depend on them.

```
 your audio capture ──push audio──▶ ┌────────────────── the engine ─────────────────┐
                                    │ Engine (1 per process) ── Session (1 per take)│
 your composer ◀──── events ─────── │   partial text, final text, running transcript│
 <vocaret-mic> ◀─ state + level ── │   level snapshot (wait-free)                  │
                                    └───────────────────────────────────────────────┘
```

To see all of it working before you write any code, run the playground:
`npm install && npm run setup && npm run playground` (see the
[README](README.md#try-it)).

The engine never opens an audio device, starts no async runtime and never
blocks the caller on inference. You capture audio; it turns PCM into text.

### What you need, by kind of host

| Your application | Engine | UI |
|---|---|---|
| Rust (Tauri, a native Rust app) | the `vocaret` crate, linked against a prebuilt install tree (`VOCARET_LIB_DIR`): sections 3 and 4 | optional: the npm packages in your webview |
| Electron or another Node host | [`@vocaret/node`](packages/node/README.md), which downloads and runs the prebuilt `vocaret-cli`: [Node and Electron](#node-and-electron) | the npm packages |
| C, C++, Swift, C#, anything with a C FFI | `include/vocaret.h` and the libraries named in `lib/vocaret-link.txt`: [C and C++](#c-and-c) | your own, or the npm packages in a webview |
| Web UI only, engine elsewhere | whatever runs the engine and forwards its events | the npm packages |

Sections 1 and 2 (the library and the model) apply to every host. Sections 3
and 4 show the Rust API; the Node and C interfaces have the same calls under
the same names, so the wiring in section 4 carries over.

The two halves are independent. The npm packages (`@vocaret/mic-button`,
`@vocaret/composer`) contain no speech engine: they take the engine's state,
level and events and render them. The crate and the C library contain no UI.
Neither needs the other, and the model file is separate from both.

Reference documentation, when you need more than this page:
[crates/vocaret/README.md](crates/vocaret/README.md) (Rust API),
[packages/node/README.md](packages/node/README.md) (Node API),
[native/include/vocaret.h](native/include/vocaret.h) (the C contract),
[native/README.md](native/README.md) (behaviour, configuration, measurements),
[packages/mic-button/README.md](packages/mic-button/README.md) (the component),
[models/README.md](models/README.md) (the model).

---

## 1. Get the native library

Download it: every [release](https://github.com/sayantanroy47/vocaret/releases)
has one archive per platform, with `SHA256SUMS`. Unpack it and you have the
install tree described below, including `bin/vocaret-cli`. Mirror the
archives in your own artifact store so that application builds do not depend
on GitHub.

| Archive | For |
|---|---|
| `windows-x64-dispatch`, `linux-x64-dispatch` | Any x86-64 CPU: a small loader to link, and two engine libraries to ship next to your executable. The loader picks one from the CPU at run time |
| `windows-x64-avx2`, `linux-x64-avx2`, `macos-x64-avx2` | Machines known to have AVX2: one static library set, nothing extra to ship |
| `macos-arm64` | Apple silicon |

Or build it yourself, once per platform:

```sh
cmake -S native -B native/build -DCMAKE_BUILD_TYPE=Release
cmake --build native/build
ctest --test-dir native/build --output-on-failure      # optional but recommended
cmake --install native/build --prefix dist
```

On Windows run these in an MSVC developer environment ("x64 Native Tools
Command Prompt"). The build fetches whisper.cpp at a pinned commit;
behind a proxy, mirror it and pass `-DVOCARET_WHISPER_DIR=<checkout>`.

The install tree is what you publish, one archive per platform:

```
dist/include/vocaret.h
dist/lib/*.lib            (lib*.a on Linux and macOS)
dist/lib/vocaret-link.txt   what to link, in order; read by the Rust build script
```

Windows only: the default build uses the dynamic C runtime (`/MD`), which
matches Rust's default. If your application is built with
`-C target-feature=+crt-static`, build the library with
`-DVOCARET_MSVC_STATIC_CRT=ON` and publish that variant instead. The Rust
build fails with a clear message if the two do not match.

If the product must start on CPUs without AVX2 (older and low-end laptops),
build `native/dispatch` instead of `native`: the same header and the same
link manifest, but `lib/` holds a small loader and you ship two engine
libraries (`vocaret-avx2`, `vocaret-sse4`) next to your executable. The
loader picks one from the CPU at run time; nothing changes in your code or in
the Rust crate. Without AVX2 the engine is correct but about 15 times slower,
so plan to tell those users. Details:
[native/README.md](native/README.md#run-time-simd-dispatch).

| Platform | Status |
|---|---|
| Windows x64, MSVC | Built and tested, including real models |
| Linux x64, g++ 11 | Built and tested, including thread and address sanitizers |
| macOS arm64 and x64 | Built and tested in CI (FakeBackend tests, link check, Rust crates); not yet run with a real model |

## 2. Get the model

One file: `ggml-parakeet-ultra-q6_k.bin` (573 MB, SHA-256
`493af766991ab61aed01eb363719566e3b633e5c92ff903282d2048242993be1`).
[models/README.md](models/README.md) explains how to produce it from public
downloads or upload the produced file to your store, and gives the attribution
text its licence (CC-BY-4.0) requires. Ship that attribution in your notices.

There is no second file: the voice-activity model is compiled into the library.

Download the model at first use, verify the hash, and keep it in the user's
application data directory. Loading takes about 0.2 s and about 660 MB of
memory while loaded. A Node host gets all of that from one call:
`install({ dir, model: { url, sha256 } })` in `@vocaret/node` downloads the
file from your store, checks the hash and returns its path.

To evaluate before you have produced that file, use the public Parakeet TDT
0.6B v3 (`npm run setup` here, `npx @vocaret/node install` in a Node
project). It loads as it is; see [models/README.md](models/README.md) for how
it compares.

## 3. Add the Rust crate

`Cargo.toml` of the host:

```toml
[dependencies]
vocaret = "1.4"     # serde support is on by default
```

Tell the build where the native install tree is, for example in
`.cargo/config.toml`:

```toml
[env]
VOCARET_LIB_DIR = { value = "third_party/vocaret", relative = true }
```

The build compares the header shipped in that tree with the one the crate's
bindings were generated from and fails with a clear message if they differ,
so a stale prebuilt library cannot be linked by accident.

Without `VOCARET_LIB_DIR` the crate builds `native/` itself with CMake
(feature `vendored`, slower, needs a C++ toolchain on every build machine).

The crate creates no runtime and spawns no threads of its own. The engine
starts a small fixed set: one ingest thread, `max_parallel_decodes` decode
workers (default 1) each using `num_threads` compute threads (default: the
physical core count, at most 8), and a short-lived loader per async load.

## 4. Wire it up

### One engine for the process, loaded at startup

```rust
use vocaret::{Engine, EngineConfig, ModelConfig};

let engine = Engine::new(EngineConfig::default())?;          // cheap
// Async: returns a plain Future completed by the engine's loader thread.
let model = engine
    .load_model_async(ModelConfig::new("stt", model_path))
    .await?;
```

`Engine` and `Model` are cheap to clone and safe to share across threads. Keep
them for the lifetime of the application. If the machine is busy with other
heavy work, lower `EngineConfig::num_threads`; a decode slows down in
proportion to how contended the cores are.

### One session per dictation take

```rust
use vocaret::SessionConfig;

let mut cfg = SessionConfig::new(model.id())
    .with_sample_rate(capture_rate)        // whatever your device gives; resampled inside
    .with_languages(["en", "de"])          // the languages your users speak
    .with_vocabulary(harness_terms());     // file names, identifiers, product words
let session = engine.open_session(&cfg)?;
```

Everything else has sensible defaults: cleanup on, partials on, built-in voice
activity detection, 650 ms end-of-utterance silence (1000 ms while the text is
mid-sentence).

### Audio in: from your capture callback

```rust
// Mono f32 in [-1, 1] (or push_audio_i16). Copies and returns; never waits on inference.
match session.push_audio(frames) {
    Ok(()) => {}
    Err(vocaret::Error::Overrun { .. }) => { /* buffer full: drop this block or retry later */ }
    Err(e) => report(e),
}
```

Push whatever block size the device delivers. Downmix to mono yourself. Do
not apply noise suppression that gates silence to digital zero if you can
avoid it; ordinary automatic gain control is fine.

### Text out: one task that renders events

```rust
use vocaret::Event;

let mut events = session.events();          // a Stream; works on any executor
while let Some(event) = events.next().await {
    match event {
        // The whole take so far. Replace the dictated region of the draft with
        // `settled + live`; draw `live` dimmed.
        Event::Partial(p) => composer.show(p.transcript_stable(), p.transcript_unstable()),
        Event::Final(t)   => composer.show(t.transcript_stable(), t.transcript_unstable()),
        Event::Finished { .. } => { composer.commit(); break; }   // after finish()
        Event::Cancelled { .. } => { composer.discard(); break; } // after cancel()
        Event::Error(e) => report(e.error),                        // one utterance failed; the session goes on
        _ => {}                                                    // SpeechStart, SpeechEnd, Flushed, Overrun
    }
}
```

Use the **transcript**, not the per-utterance `text`, unless you have a reason:
it is already joined across pauses, cleaned, and has its punctuation repaired
when a pause fell in the middle of a sentence.

- `transcript_stable()` is the text of the utterances that are finished. It
  never changes once shown.
- `transcript_unstable()` is the live tail: the utterance being spoken right
  now. It can still change until that utterance's final arrives, typically a
  fraction of a second after the speaker pauses. Draw it dimmed.
- If you want a middle tier inside the live utterance, `Partial::stable()`
  is the part later partials will not change (the final still may, for
  example when a stutter is removed).

If you build text yourself from the per-utterance `text`, follow each final's
`join` field (`Join::First`, `Sentence`, `Continue`, `None` for an empty final, or `Replace`
when the user corrected the previous final in a new utterance: delete that final's text and
insert this one, which is the corrected whole). If you prefer
a blocking thread to an async task, use `session.blocking_events()` the same
way; both end by themselves when the session is closed.

Insert the transcript at the caret position that was current when the take
started, and keep replacing that region until `Finished`.

### Stop, cancel, start again

| User action | Call | What follows |
|---|---|---|
| Stops dictating (button, hotkey) | `session.finish()` | The remaining audio is decoded, the last `Final` arrives, then `Finished` |
| Releases a push-to-talk key, or presses Send in mid-sentence | `session.flush()` | "Final now": the utterance in progress ends at the audio pushed so far, its `Final` arrives without the endpoint wait, then `Flushed`. The take goes on: the next audio starts a new utterance and the transcript continues |
| Aborts (Esc) | `session.cancel()` | In-flight work stops, `Cancelled` arrives, nothing more |
| Starts a new take with the same settings | `session.reset()` | A new take begins; the transcript starts empty |
| Closes the composer | drop the last `Session` handle (or `session.close()`) | Non-blocking; in-flight work is aborted; any task or thread waiting on events ends at once |

`flush()` is always answered by one `Flushed`, also when nothing was being
said, so a host can wait for it without knowing whether speech had started.
For push-to-talk, open the session with `SessionConfig::push_to_talk()`
(`vad_mode: Off`: everything between press and release is the utterance),
push while the key is down, call `flush()` on release and insert the text
when `Flushed` arrives. `finish()` is still what ends the take.

All of these return immediately and can be called from any thread. The event
stream does not keep the session alive: when your last `Session` handle is
gone the session closes and the stream ends.

For short recordings there is also a one-call form, `session.transcribe(&req)`
(or `transcribe_async`), which pushes, finishes and returns the transcript for
the whole take. A failed utterance does not fail the call; such errors are
listed in the response next to the text.

### Keep the vocabulary current

When the set of likely terms changes (another file opened, another agent
selected), update the running session; it applies from the next decode:

```rust
use vocaret::Context;
let mut context = Context::new();
context.vocabulary = harness_terms();
session.set_context(&context)?;
```

Give terms as they should be written (`kubectl`, `useEffect`, `S3 Bucket`).
Keep the list to what is plausible right now (tens to a few hundred terms),
not the whole project. Terms the engine applied are flagged on the words of a
`Final`, so the UI can mark them.

What to expect: on developer sentences mixing German and English, a matching
vocabulary cut the error rate from 19.3% to 9.9% and 86% of the listed terms
came out right. It is not a guarantee; a term the model hears as a very
different word can still be missed. With a vocabulary set, the final decode
takes 15 to 33% longer.

### Cleanup options

By default the text has fillers ("uh", "um", "äh"), stutters and repeats
removed, punctuation tidied, spoken self-corrections applied ("to Redis, no
wait, Postgres" -> "to Postgres") and spoken symbols turned into characters
("src slash app dot tsx" -> `src/app.tsx`, "dash dash watch" -> `--watch`,
"slash compact" -> `/compact`). The verbatim text is in `verbatim_text` and
removed words are flagged in `words`.

A correction can arrive as its own utterance when the user pauses before it
("...sessions to Redis." (pause) "No wait, Postgres."). That final has
`join == Join::Replace`: its text replaces the previous final's. With
self-correction on, `transcript_stable` therefore stops before the last final
rather than at its closing punctuation. To change it:

```rust
use vocaret::{Cleanup, CleanupFlags};
cfg.cleanup = Cleanup::Off;                                                       // verbatim
cfg.cleanup = Cleanup::Custom(CleanupFlags::DEFAULT.with_self_correction(false)); // no repairs, no Replace
cfg.cleanup = Cleanup::Custom(CleanupFlags::DEFAULT.with_spoken_symbols(false));  // prose only
```

Also opt-in: `with_spoken_punctuation(true)` ("comma", "new line", "Komma",
"neue Zeile") and `with_numbers(true)`.

### Voice commands

With the default cleanup, a command spoken as the last sentence of an
utterance comes back in `Transcript::command` (C: `vocaret_event.command`)
and its words are not in `text` or `transcript`:

| said | `CommandKind` | host does |
|---|---|---|
| "Replace X with Y." / "Change X to Y." / "Swap X for Y." | `Replace` (`target`, `replacement`) | find `target` in the draft loosely ("use state" is `useState`), replace it in the same identifier style |
| "Delete X." / "Delete the word X." | `Delete` (`target`) | remove it |
| "Delete the last word / sentence." / "Remove the previous word." | `DeleteLastWord` / `DeleteLastSentence` | |
| "New line." / "Start a new paragraph." | `NewLine` / `NewParagraph` | insert a line break |
| "Make that a list." / "Turn these into bullets." / "... a numbered list." | `BulletList` / `NumberedList` | turn the take's text into list items |
| "Scratch that." / "Undo that." / "Take that back." (on its own) | `Undo` | undo the previous dictation or command |
| "Send it." / "Clear everything." | `Send` / `Clear` | |

German: "Ersetze X durch Y.", "Lösch das letzte Wort.", "Neue Zeile.", "Mach
daraus eine Liste.", "Streich das.", "Abschicken.", "Lösch alles.". "Please"
and "bitte" around a command do not matter ("New line, please.").

Insert `text` first, then apply the command. The engine does not know the
draft, so applying it is the host's job; if a `Replace`/`Delete` target is
not in the draft, dictate `command.said` instead.

A message to an agent is full of instructions that use the same verbs, so
the engine dictates these rather than reporting a command: a question ("Can
you send it?"); a `Replace` or `Delete` whose target starts with an article or
a pronoun, which names a thing rather than the words to change ("Change the
timeout to thirty seconds.", "Remove it from the list.", "Lösche die alten
Logs."); and one with "in the ..." inside it ("Replace dollars with euros in
the pricing table."). To edit such words, say them as they are written
("Replace timeout with deadline.") or quote them ("Delete the word the.").
"Literally send it." dictates the words. Inline, "new line", "new paragraph"
and "bullet point" between sentences become line breaks and `- ` items in
`text`. A web host can use `packages/composer`, which does all of this for a
`<textarea>`.

Each `Word::original` (C: `word_originals`) is what was heard where a stage
rewrote the word: "readies" for `Redis`, "source slash app" for
`source/app`, or the words a self-correction replaced. Offer it as a
one-click alternative.

### Shutting down

Dropping the last `Engine` handle aborts decodes and joins the engine's
threads. That is bounded but blocking, so do it off the UI thread (for
example in `spawn_blocking`) during application exit. Events already queued
are still delivered to a consumer that keeps polling.

### Errors

Every call returns `vocaret::Result`. `Error` is a typed enum with one
variant per native status (`ModelNotFound`, `InvalidConfig`, `Overrun`,
`Unsupported`, `Shutdown`, ...), each carrying a message; with serde it
serialises as `{"kind": "...", "code": n, "message": "..."}` for forwarding to
a UI. Nothing panics or aborts across the library boundary.

| Situation | What you see | What to do |
|---|---|---|
| Model file missing or damaged | `ModelNotFound` / `ModelInvalid` from `load_model*` | Re-download, verify the hash |
| A language the model lacks | `Unsupported` from `open_session` | Remove it from `languages` |
| Capture outruns the engine | `Overrun` from `push_audio` | Drop the block or retry; or set `OverrunPolicy::DropOldest` |
| Engine destroyed while a session is open | `Shutdown` | Stop using the session |
| Call from inside the log callback or a waker | `CallbackReentry` | Move the call out of the callback |

Configuration types implement `Serialize`/`Deserialize`, so settings can live
in your own config file; see "Configuration from JSON/TOML" in the crate
README. Unknown keys are rejected, so a typo in a settings file is an error
rather than a silently ignored setting.

## Node and Electron

`@vocaret/node` runs the engine as a child process (the prebuilt
`vocaret-cli` from the release archive) and gives you the same session as
above: push audio, receive events, `finish`, `flush`, `cancel`, `reset`,
`setContext`. There is no native addon to build, and it fetches the engine
and the model itself:

```ts
import { Engine, install } from '@vocaret/node';

// Once per machine: the engine build for this platform and the model, each
// checked against its SHA-256. Later calls find them and return at once.
const { cli, model } = await install({
  dir: path.join(app.getPath('userData'), 'vocaret'),
  model: { url: 'https://downloads.example.com/ggml-parakeet-ultra-q6_k.bin', sha256: '493af766…' },
});

const engine = new Engine({ cli, model, languages: ['en', 'de'] });
engine.on('event', (e) => window.webContents.send('dictation:event', e));   // to the renderer
engine.on('level', (l) => window.webContents.send('dictation:level', l));
await engine.start();

ipcMain.on('dictation:audio', (_e, pcm) => engine.pushAudio(pcm));          // from the renderer's capture
ipcMain.on('dictation:stop', () => engine.finish());
```

Leave `model` out and `install()` downloads the public Parakeet TDT 0.6B v3
instead; `mirror` points it at your own copy of the release archives. To
bundle the engine with the application rather than download it at first run,
run `npx @vocaret/node install --dir resources/vocaret --no-model` at build
time and pass `dir` to `Engine`.

Events carry the same fields as in Rust, under the C names (`transcript`,
`transcript_stable_bytes`, `words`, `command`); `@vocaret/composer` consumes
them directly, and `Command`, `Join`, `WordFlag` and `splitTranscript()` are
there for a host that reads them itself. Everything in section 4 about the
transcript, stop and cancel, vocabulary, cleanup and commands applies. The
full API, the option table and a microphone capture example are in
[packages/node/README.md](packages/node/README.md); `apps/playground` is a
complete host in two files.

## C and C++

Link the libraries that `lib/vocaret-link.txt` names, in its order, and
include `vocaret.h`. The header documents every call; this is the whole flow:

```c
#include "vocaret.h"

vocaret_engine_config ec;
vocaret_engine_config_init(&ec);
vocaret_engine *engine;
if (vocaret_engine_create(&ec, &engine) != VOCARET_OK) fail(vocaret_last_error_message());

vocaret_model_config mc;
vocaret_model_config_init(&mc);
mc.id = "stt";
mc.path = "ggml-parakeet-ultra-q6_k.bin";
vocaret_engine_load_model(engine, &mc);            /* blocking; vocaret_engine_load_model_async does not block */

vocaret_session_config sc;
vocaret_session_config_init(&sc);
sc.model_id = "stt";
sc.input_sample_rate = 48000;                      /* whatever your device gives */
sc.languages = "en,de";
vocaret_session *session;
vocaret_session_open(engine, &sc, &session);

/* From the capture callback: copies and returns. */
vocaret_session_push_audio(session, samples, sample_count);

/* When the user stops. */
vocaret_session_finish(session);

/* On another thread: render events until the take is done. */
for (;;) {
    vocaret_event *ev = NULL;
    if (vocaret_session_poll(session, 100, &ev) != VOCARET_OK) break;
    if (!ev) continue;                             /* nothing within 100 ms */
    if (ev->kind == VOCARET_EVENT_PARTIAL || ev->kind == VOCARET_EVENT_FINAL)
        show(ev->transcript, ev->transcript_stable_bytes);
    int done = ev->kind == VOCARET_EVENT_FINISHED || ev->kind == VOCARET_EVENT_CANCELLED;
    vocaret_event_free(ev);
    if (done) break;
}

vocaret_session_close(session);
vocaret_engine_destroy(engine);
```

`native/tools/link-check/main.c` is a complete program built from nothing but
the install tree. The Rust crate handles the following for you; a C or C++
host must do them itself:

- Compare `vocaret_abi_version()` with `VOCARET_ABI_VERSION` at startup and
  refuse to continue on a mismatch.
- Initialise every config struct with its `vocaret_*_init` function (an
  inline wrapper that passes your own `sizeof`). For `partials`,
  `suppress_hallucinations`, `quality`, `gpu` and `log_level`, 0 is a real
  value, not "default", so a zero-filled struct is not a default struct.
- Set `struct_size = sizeof(...)` on structs the library fills (`vocaret_level`,
  `vocaret_engine_stats`, `vocaret_model_info`).
- Do not call `vocaret_session_close` while another thread may be inside or
  about to enter a call on the same session. To stop a poller thread: call
  `vocaret_session_wake`, join the thread, then close.

## 5. The mic button

`@vocaret/mic-button` is a separate package: a `<vocaret-mic>` custom
element drawn on a canvas, with no runtime dependencies. It knows nothing
about the engine; you feed it two things, a state and a level.

### Install and place it

`npm install @vocaret/mic-button`, then in the composer:

```html
<script type="module">
  import '@vocaret/mic-button/define';      // registers <vocaret-mic>
</script>

<vocaret-mic preset="flat" visual="bars" size="40" label="Dictate"></vocaret-mic>
```

The button is a round mic that stretches into a pill while recording and
shows a live visualisation inside it. It overlays neighbouring content when
it opens and does not change layout.

### Connect it to the session

```ts
const mic = document.querySelector('vocaret-mic');

// 1. Clicks (and Space/Enter) ask the host to start or stop.
mic.addEventListener('toggle', () => host.toggleDictation());

// 2. State: set it whenever it changes.
mic.state = 'idle';        // 'idle' | 'listening' | 'speech' | 'finalizing' | 'error' | 'disabled'

// 3. Level: call every animation frame (or at 30 Hz) while a session is open.
mic.setLevel({ rms, peak, speechProb, bands });   // bands: 8 numbers, all values 0..1
```

On the Rust side the level comes from `session.level()`, which is wait-free
and meant to be read at display rate from any thread. It falls back to zero
by itself when audio stops arriving, and is cleared on finish and cancel, so
you can simply read it every frame:

```rust
let l = session.level()?;      // Level { state, rms, peak, speech_prob, bands: [f32; 8], audio_ms }
ui.send_level(l);              // your IPC to the UI; 11 floats and a state per frame
```

State mapping:

| Host / engine situation | `mic.state` |
|---|---|
| No session open | `idle` |
| Session open, `Level::state == Listening` | `listening` |
| `Level::state == Speech` | `speech` |
| `Level::state == Finalizing` (after `finish()` or at an endpoint) | `finalizing` |
| `Finished` or `Cancelled` | `idle` |
| Microphone or engine error | `error` |
| Dictation unavailable (model still downloading) | `disabled` |

### Make it yours

Every visual property is configurable, and each can be set three ways with
this precedence: JS options, then HTML attributes, then CSS custom properties
(`--vocaret-mic-*`, inherited from ancestors), then the preset.

```html
<!-- flat single colour, no shadow or glow, squarer corners -->
<vocaret-mic preset="flat" visual="bars" accent="#0a7cff" radius="0.35" shadow="0" glow="0"></vocaret-mic>
```

```css
/* or from your design tokens */
.composer { --vocaret-mic-accent: var(--brand); --vocaret-mic-fill: flat; --vocaret-mic-bg: var(--surface-2); }
```

- **Visuals** (`visual`): `strands`, `bars`, `line`, `dots`, `history`, `meter`.
- **Presets** (`preset`): `default`, `flat`, `mono`, `outline`, `glass`, `neon`, `compact`.
- **Colour**: `fill` (`gradient` or `flat`), `accent`, `accent-2`, `bg`, `fg`,
  `on-accent`, `error`, `border`, per-state accents, `surface-opacity`.
- **Shape and size**: `size`, `stretch` or `open-width`, `radius`, `border-width`,
  `shadow`, `glow`, `expand` (`start`, `end`, `center`), `open` (`active` or
  `always`), `icon`, `icon-side`.
- **Visual tuning**: `bar-count`, `bar-width`, `bar-gap`, `line-width`, `gain`,
  `smoothing`, `speed`, `mirror`.
- **Motion and theme**: `motion` (`auto` follows the reduced-motion setting),
  `fps`, `theme`.

The gallery (`npm run playground:mic-button` in this repository) has every
preset, every visual in every state, and a playground that prints the
snippet for whatever you configure. The full option table is in the package
README. The button exposes `aria-pressed`, `aria-busy` and a status text, and
keeps a visible focus ring.

## 6. Recommended settings

| Setting | Recommendation | Why |
|---|---|---|
| `EngineConfig::num_threads` | Leave at default; lower it on machines that run heavy work alongside | Decoding scales with free cores |
| `EngineConfig::memory_budget_bytes` | Set it if you must cap memory | Loads and sessions fail with `BudgetExceeded` instead of growing |
| `SessionConfig::languages` | Exactly the languages spoken, e.g. `en`, `de` | Only these are reported; the model transcribes what it hears |
| `SessionConfig::cleanup` | Default | Verbatim text stays available |
| `SessionConfig::endpoint_open_silence` | Default (1000 ms) | Avoids cutting a sentence at a thinking pause |
| `SessionConfig::overrun_policy` | `Reject` for push-to-talk; `DropOldest` for always-listening | Decide what happens if audio piles up |
| Vocabulary | Tens to a few hundred current terms | Large irrelevant lists do not help |

Measured on an 8-core desktop CPU: the final text arrives about 0.04 s after
the end-of-speech pause is confirmed (0.13 s on 4 threads), a 10-second
utterance decodes in 0.5 s (0.76 s on 4 threads), the first live text appears
within a few hundred milliseconds of speech starting.

## 7. Checklist

- [ ] Native install tree mirrored per platform; `VOCARET_LIB_DIR` set in the build (Rust), or `install()` called at start or `vocaret-cli` shipped with the application (Node).
- [ ] Model downloaded, hash verified, attribution in the product notices.
- [ ] One `Engine`, model loaded asynchronously at startup, `disabled` button until ready.
- [ ] Capture thread only calls `push_audio`; one task renders events; UI reads `level()` per frame.
- [ ] Stop calls `finish()`, Esc calls `cancel()`, the composer waits for `Finished`/`Cancelled`.
- [ ] Vocabulary updated with `set_context` when the harness context changes.
- [ ] Engine dropped off the UI thread at exit.
- [ ] macOS: CI builds and tests there on the test backend only; run your application with a real model before shipping (not done in this repository).
