# vocaret

Safe Rust API for **Vocaret native**: streaming speech-to-text for chat
composers. It's a C++ core (Parakeet and Whisper backends on ggml) behind a C
ABI (`native/include/vocaret.h`), linked statically into your app. Your app
captures the microphone, and Vocaret turns the PCM you push into partial text
while the user speaks and cleaned final text at each pause, plus one running
transcript of the whole take that a composer can display as is.

**Recommended model: Parakeet Ultra q6_k** (`models/ggml-parakeet-ultra-q6_k.bin`,
family `parakeet`). Its weights are licensed CC-BY-4.0: shipping them requires
attribution to Moondream and NVIDIA. Voice activity detection (Silero v6.2.0) is
built into the library, so no VAD file is needed.

- One `Engine` per process loads models once (by id) and shares them across sessions.
- A `Session` is one dictation stream. You push audio and pull `Event`s
  (`SpeechStart`, `Partial`, `SpeechEnd`, `Final`, `Finished`, `Flushed`,
  `Cancelled`, `Overrun`, `Error`), and you can `finish`, `flush`, `reset`,
  `cancel` or `close` it. `flush` is "final now": the utterance in progress
  ends at the audio pushed so far and the session keeps listening.
- `Engine`, `Session` and `Events` are `Send + Sync`.
- **No runtime of its own:** the crate starts no async runtime and spawns no
  threads. The async `Stream` is driven by the library's notify hook, so it
  runs on whatever executor you already have.

## Getting the native library

`vocaret-sys` (`links = "vocaret"`) decides how to link in its build script.
It never runs bindgen: `src/bindings.rs` is pregenerated and checked in
(`crates/vocaret-sys/scripts/regen-bindings.{ps1,sh}`).

### Prebuilt (recommended for apps and CI)

Every [release](https://github.com/sayantanroy47/vocaret/releases) has the
native library prebuilt for each platform. Download the archive for yours
(or build it: `cmake --install ... --prefix dist`, see `native/README.md`),
and mirror it in your artifact store. It unpacks to an install tree:

```
dist/include/vocaret.h
dist/lib/vocaret.lib vocaret_parakeet.lib whisper.lib ggml.lib ggml-cpu.lib ggml-base.lib   (lib*.a on Unix)
dist/lib/vocaret-link.txt
```

In the consuming build, unpack it and point `VOCARET_LIB_DIR` at the prefix or
at its `lib/` directory. Nothing native is compiled then:

```sh
curl -fsSLO https://github.com/sayantanroy47/vocaret/releases/download/v1.4.0/vocaret-1.4.0-linux-x64-avx2.tar.gz
mkdir -p third_party && tar -xzf vocaret-1.4.0-linux-x64-avx2.tar.gz -C third_party
VOCARET_LIB_DIR=$PWD/third_party/vocaret-1.4.0-linux-x64-avx2 cargo build --release
```

Or set it per project in `.cargo/config.toml`:

```toml
[env]
VOCARET_LIB_DIR = { value = "third_party/vocaret", relative = true }
```

The path must be absolute; `relative = true` makes Cargo resolve it against
the directory that holds `.cargo/`. A relative path given any other way is
refused, because a build script would look for it inside the crate's own
sources.

On Windows the release archives use the dynamic C runtime (`crt:md`, Rust's
default). If you build with `-C target-feature=+crt-static`, build the
library yourself with `-DVOCARET_MSVC_STATIC_CRT=ON` (`crt:mt`).

### Vendored (feature `vendored`, default)

If `VOCARET_LIB_DIR` is unset, `native/` is built with CMake (Release, Ninja if
`CMAKE_GENERATOR` says so) into `OUT_DIR`. The source is found at
`VOCARET_NATIVE_DIR`, or at `../../native` relative to `vocaret-sys`.
`VOCARET_MSVC_STATIC_CRT` is set from the Rust target's `crt-static`, so the CRTs
always match. `VOCARET_WHISPER=OFF` builds the fake backend only, which is
quick for tests. The first build compiles whisper.cpp/ggml and takes minutes.

### The link manifest

What to link comes only from `lib/vocaret-link.txt`:

```
cxx:msvc          first line: C++ runtime (msvc | libstdc++ | libc++)
crt:md            second line: MSVC C runtime of the archives (md | mt | none)
static:vocaret   cargo:rustc-link-lib=static=vocaret  (in link order)
static:whisper
search:C:/VulkanSDK/1.3.296.0/Lib   cargo:rustc-link-search=native=...  (GPU builds)
system:advapi32   cargo:rustc-link-lib=dylib=advapi32
framework:Metal   cargo:rustc-link-lib=framework=Metal  (Apple)
```

The build fails with a clear message, quoting the offending line, in any of
these cases:
- The manifest is missing.
- A line is unknown.
- `crt:` disagrees with the Rust target (`+crt-static` needs `mt`, otherwise `md`).
- An MSVC manifest is used for a non-MSVC target, or the other way round.

The C++ runtime is added last: nothing for `msvc`, `c++` for `libc++`,
`stdc++` for `libstdc++`. With feature `static-libstdcxx` it links
`libstdc++.a` from the directory reported by `$CXX -print-file-name=libstdc++.a`
(`CXX_<target>`, `TARGET_CXX` or `CXX` are respected; the default is `c++`).
Downstream build scripts can read `DEP_VOCARET_INCLUDE` and `DEP_VOCARET_LIB_DIR`.

## Feature flags

| Feature | Default | Effect |
|---|---|---|
| `serde` | yes | `Serialize`/`Deserialize` on all configs, requests, responses, events and `Error` |
| `vendored` | yes | build `native/` with CMake when `VOCARET_LIB_DIR` is unset |
| `log` | no | `LogHandler::log_crate()` forwards native logs to the `log` crate (target `vocaret`) |
| `static-libstdcxx` | no | link libstdc++ statically when the manifest says `cxx:libstdc++` |
| `no-link` | no | emit no link directives (type-checking, docs.rs, link-free unit tests) |

## Quick start (blocking)

```rust
use vocaret::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};

fn main() -> vocaret::Result<()> {
    let engine = Engine::new(EngineConfig::default())?;

    // BLOCKING: reads and builds the weights. Prefer load_model_async on UI threads.
    let model = engine.load_model(&ModelConfig::new("ultra", "models/ggml-parakeet-ultra-q6_k.bin"))?;

    let config = SessionConfig::new(model.id())
        .with_sample_rate(48_000)                  // whatever your capture produces
        .with_languages(["en", "de"])
        .with_vocabulary(["kubectl", "useState"]);
    let session = engine.open_session(&config)?;

    // From the audio callback (non-blocking: copies and returns).
    session.push_audio(&vec![0.0f32; 480])?;

    // From any thread. The iterator ends after Finished/Cancelled, when the
    // session is closed, or when the engine is gone and the queue is drained.
    session.finish()?;
    for event in session.blocking_events() {
        match event {
            // The whole take so far: settled part + live tail.
            Event::Partial(p) => println!("{}[{}]", p.transcript_stable(), p.transcript_unstable()),
            Event::Final(t) => println!("final: {} (take: {})", t.text, t.transcript),
            _ => {}
        }
    }
    Ok(())
}
```

The configs are plain structs with public fields. The `with_*` methods cover
what most hosts set (`with_sample_rate`, `with_languages`, `with_vocabulary`,
`with_context`, `with_cleanup`, `with_word_details`, `with_partials`,
`with_vad_mode`, `with_overrun_policy`, `with_endpoint_silence_ms`,
`with_endpoint_open_silence`, `with_initial_language`, `with_quality`,
`push_to_talk`; on `EngineConfig`, `with_num_threads`,
`with_max_parallel_decodes`, `with_memory_budget`, `with_log` and
`with_log_handler`); assign any other field directly:

```rust
let mut config = vocaret::SessionConfig::new(model.id()).push_to_talk();
config.endpoint_silence_ms = 800;
```

`Session::transcribe(&TranscribeRequest)` does push, finish and collect in one
blocking call; `TranscribeResponse::transcript` is the whole take as one clean
string.

## Async, on any executor

`Session::events()` is a `futures_core::Stream<Item = Event>`. When the native
event queue becomes non-empty, the library calls a notify hook on its own
thread. The hook wakes the task, which drains the queue with zero-timeout polls.
Nothing blocks the executor, and nothing here knows which executor it is. This
example uses a ten-line `block_on` with no dependencies:

```rust
use vocaret::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};
use std::future::Future;
use std::sync::Arc;
use std::task::{Context, Poll, Wake, Waker};

fn block_on<F: Future>(fut: F) -> F::Output {
    struct Unpark(std::thread::Thread);
    impl Wake for Unpark { fn wake(self: Arc<Self>) { self.0.unpark() } }
    let waker = Waker::from(Arc::new(Unpark(std::thread::current())));
    let mut cx = Context::from_waker(&waker);
    let mut fut = std::pin::pin!(fut);
    loop {
        if let Poll::Ready(v) = fut.as_mut().poll(&mut cx) { return v; }
        std::thread::park();
    }
}

fn main() -> vocaret::Result<()> {
    let engine = Engine::new(EngineConfig::default())?;
    block_on(async {
        let model = engine.load_model_async(ModelConfig::new("ultra", "models/ggml-parakeet-ultra-q6_k.bin")).await?;
        let session = engine.open_session(&SessionConfig::new(model.id()))?;
        let mut events = session.events(); // 'static + Send: can move into a task
        // ... push_audio from the capture thread, finish() when the user stops ...
        session.finish()?;
        while let Some(event) = events.next().await { // or futures::StreamExt::next
            match event {
                Event::Partial(p) => println!("~ {}", p.transcript),
                Event::Final(t) => println!("= {}", t.transcript),
                Event::Finished { .. } => break,
                _ => {}
            }
        }
        // The stream ended (closed / engine gone) or we broke out.
        Ok(())
    })
}
```

Under tokio the same code runs inside `tokio::spawn`: the host's runtime is
used and the library creates none. Destroying the engine joins the core's
threads, which is bounded but blocking, so call `engine.shutdown()` through
`spawn_blocking` there. `Session::transcribe_async(req)` is the async one-shot.
`Engine::load_model_async` returns a plain `Future` that is completed by the
core's loader thread.

## Threading and blocking contract

| Call | Blocks? |
|---|---|
| `push_audio`, `push_audio_i16`, `finish`, `flush`, `reset`, `cancel`, `set_context`, `close` | No (copies and returns; never waits on inference) |
| `level()` | No, wait-free: just read it every animation frame. It decays to zero within about 100 ms when no audio arrives and is cleared on `finish`/`cancel`, so no UI-side timeout is needed |
| `try_next_event()`, the `events()` stream | No |
| `open_session`, dropping a `Session` | No (closing aborts in-flight work) |
| `Engine::load_model_async` | No |
| `Engine::load_model` | **Yes**: seconds for large models, and it holds off `Engine::shutdown` / the last drop until the load finishes. Apps should use `load_model_async`, which shutdown aborts |
| `next_event(Some(t))` / `next_event(None)`, `blocking_events()` | **Yes**, up to the timeout |
| `transcribe` | **Yes**, until the request is transcribed |
| `Engine::shutdown` / dropping the last `Engine` clone | **Bounded**: aborts decodes, joins the core's threads |

- **Threads:** every method takes `&self` and can be called from any thread
  concurrently, which matches the header's guarantee for the C handles. If
  several consumers read one session's events, each event goes to exactly one
  of them. The crate creates no runtime and spawns no threads; the core starts
  `max_parallel_decodes` decode workers, one ingest thread, and a short-lived
  loader per in-flight async load.
- **Ending a wait:** `next_event(None)` and `blocking_events()` make one blocking
  native poll. `session.close()` from another thread, or dropping the last
  `Session` handle, ends it at once: the crate calls `vocaret_session_wake`,
  so the waiter gets `Err(Closed)` or the iterator ends. The native session is
  closed when the last native call in flight has returned. No call ever runs
  on a freed handle, and the host never has to join its polling thread first.
  The iterator doesn't keep the session open.
  The only exception is closing from inside a log callback or another
  session's waker, where the header allows no call into the library. The
  session is marked closed at once, and the wake and the native close happen
  at the next API call made outside a callback, on whichever thread makes it.
  Closing wakes the session's streams, which runs their wakers on the closing
  thread, and waits for a waker of this session that is running on another
  thread: a waker must not block on a lock the closing thread holds.
- **Streams don't keep sessions alive either:** `Events` holds a weak
  reference. When the host drops its last `Session`, the native session closes
  (`stats().sessions_open` drops, the model can be unloaded) and the stream
  ends with `ended_by() == Some(&Error::Closed)`. `Events::session()` returns
  `Option<Session>` (an upgrade, `None` once the session is gone).
- **Engine gone:** after the engine is destroyed, events already queued (for
  example a final decoded just before) are still delivered. Then polling reports
  `Error::Shutdown`: `next_event` returns it, and streams and iterators end
  (`ended_by()` says why). Other calls return `Error::Shutdown`.
- **Callbacks:** the log closure (`EngineConfig::with_log`, or
  `LogHandler::log_crate()`) and wakers can run on library threads. The log
  closure may also run on your thread during `load_model`, and on several
  threads at once. Calling any vocaret API from inside them returns
  `Error::CallbackReentry` instead of deadlocking. A waker may drop the last
  handle of its own session (the core allows closing a session from its own
  hook).
- **No panics across FFI:** every callback catches unwinds, strings from C are
  read lossily, and unknown enum values map to `Unknown` variants.

## What comes back: cleaned text, the running transcript, joins

**Cleanup is on by default.** A rule-based stage edits the decoder's text:
fillers ("um", "uh", German "äh"), stutters and restarts ("I I think", "we
should we should go") and the punctuation/capitals around what it removed.
`text` is the cleaned text, and `verbatim_text` is what the model wrote. Removed
words stay in `Transcript::words` with `removed: true`, so a UI can offer to
restore them. Also on by default: self-correction ("to Tom, no wait, to Jerry"
becomes "to Jerry"; "30 seconds, sorry, 60 seconds" becomes "60 seconds") and
spoken symbols ("src slash app dot tsx" becomes `src/app.tsx`, "dash dash
watch" becomes `--watch`). Two rules are opt-in: spoken punctuation ("comma",
"new line") and numbers ("twenty percent" becomes "20%").

```rust
use vocaret::{Cleanup, CleanupFlags};
sc.cleanup = Cleanup::Default;                                                   // fillers, repeats, hygiene, self-correction, symbols
sc.cleanup = Cleanup::Off;                                                       // text == verbatim_text
sc.cleanup = Cleanup::Custom(CleanupFlags::DEFAULT.with_numbers(true));          // add a rule
```

In JSON this is `"default"`, `"off"` or `{"fillers": true, "repeats": true,
"hygiene": true, "numbers": true}`, where missing rules are off and an unknown
rule name is an error. `Cleanup::from_bits` parses a raw C mask. It rejects
unknown bits, and it rejects `VOCARET_CLEANUP_OFF` mixed with rules.
PARTIALs only get the rules that never change settled text: fillers, hygiene
and spoken punctuation.

**The running transcript.** Every `Partial` and `Final` carries `transcript`:
the whole take since the session was opened or reset. That is every non-empty
final, joined, followed by the live partial. When a later utterance turns out
to continue a sentence, the final's closing period is repaired in it. A
composer can display it without doing any string surgery:

```rust
use vocaret::Event;
match &event {
    Event::Partial(p) => render(p.transcript_stable(), p.transcript_unstable()),
    Event::Final(t) => render(t.transcript_stable(), t.transcript_unstable()),
    _ => {}
}
// render(settled, live): draw `settled` normally and `live` greyed out; replace
// the whole composer draft with settled + live on every event.
```

There are three tiers:
- **Settled** (`transcript_stable()`): the finished utterances. A final can
  still change its own utterance's text when it arrives (the final-only
  cleanup rules, repeats, self-correction and numbers, run on it, and a
  rejected utterance comes back empty), so the utterance in progress is never
  part of the settled text.
- **Live** (`transcript_unstable()`): the utterance in progress, which is live
  until its final arrives.
- **Middle tier, optional:** `Partial::stable()` says which part of the live
  utterance later *partials* will not change. Use it if you want to draw that
  part differently. Its final may still rewrite it.

All of these split on a character boundary, never inside a code point.
`TranscribeResponse::transcript` is the final value of the transcript.

**Joins.** Each `Final` says how its `text` attaches to the previous non-empty
final of the take, in `join`:
- `Join::First`: the first one.
- `Join::Sentence`: a new sentence.
- `Join::Continue`: the same sentence. The previous final's `.`/`?`/`!` was
  only a pause, and the transcript already has the corrected punctuation.
- `Join::None`: a final without text (a rejected utterance). Nothing joins and
  the transcript is unchanged.
- `Join::Replace`: the user corrected the previous final in a new utterance
  ("...to Redis." (pause) "No wait, Postgres."). This `text` is the corrected
  whole and replaces the previous final's text; `words` cover both
  utterances. Only with self-correction, which is also why
  `transcript_stable` then stops before the last final.

If you build text from `text` yourself instead of using `transcript`, follow
`join`. Values newer than this crate arrive as `Join::Unknown(n)`.

**Commands.** A final whose last sentence was a voice command ("Replace X
with Y.", "New line.", "Make that a list.", "Scratch that.", "Send it.") has
`command: Some(Command { kind, target, replacement, said })`; those words are
not in `text`. Insert `text`, then apply the command to your draft; when a
`Replace`/`Delete` target is not in the draft, insert `said` instead. See
[INTEGRATION.md](https://github.com/sayantanroy47/vocaret/blob/main/INTEGRATION.md#voice-commands). `CleanupFlags::commands`
turns this off. `Word::original` holds what was heard where a stage rewrote a
word, for one-click alternatives.

## Voice activity and endpointing

Silero v6.2.0 is compiled into the library. `VadMode::Auto` (the default) uses
it, and `EngineConfig::vad_model_path` only replaces it with another ggml Silero
file. Builds without whisper.cpp, and fake-backend sessions, use the energy VAD.

An utterance ends after `endpoint_silence_ms` of silence (default 650 ms)
**when its text ends a sentence**. While the latest decode does not end with
`.`, `?` or `!`, the engine waits `endpoint_open_silence` instead, so a thinking
pause in the middle of a sentence does not cut it:

```rust
use vocaret::EndpointOpenSilence;
sc.endpoint_open_silence = EndpointOpenSilence::Default;        // 1000 ms
sc.endpoint_open_silence = EndpointOpenSilence::Millis(1500);   // endpoint_silence_ms ..= 10000
sc.endpoint_open_silence = EndpointOpenSilence::Off;            // always endpoint_silence_ms
```

This needs decode text, so keep partials on. A value outside the range is
`Error::InvalidConfig`, and `Millis(0)` / `Millis(u32::MAX)` are rejected as
`Error::InvalidRequest` (those values are the C sentinels).

## Two models and phrase commits

```rust
use vocaret::{CommitPause, ModelConfig, SessionConfig};
let big = engine.load_model(&ModelConfig::new("turbo", "models/ggml-large-v3-turbo-q5_0.bin"))?;
let draft = engine.load_model(&ModelConfig::new("tiny", "models/ggml-tiny.bin"))?;
let mut sc = SessionConfig::new(big.id());
sc.partial_model_id = Some(draft.id().into()); // partials from tiny, commits/finals from turbo
sc.commit_pause = CommitPause::Millis(300);    // opt in; Default and Off both mean no pause commits
sc.commit_min_speech_ms = Some(2000);          // None = library default (2000)
let session = engine.open_session(&sc)?;
```

A pause inside an utterance commits the phrase before it. That phrase is
decoded in the background with the main model, and its text becomes settled
(`Partial::stable()`). There is still one `Final` per utterance. With a draft
model, only committed text settles.

Pause commits are off unless you set `CommitPause::Millis`. They bring the
final of a long utterance sooner on a slow model but cost accuracy at the
joins (0.5 to 2.6 points of word error rate in the benchmark here), so leave
them off with Parakeet, which is fast enough without them.

## Model families

The engine picks the backend from the model file. `Engine::model_info` says
which one it is and what it can do:

```rust
let info = engine.model_info(model)?;
println!("{} ({})", info.model_type, info.family);   // "parakeet-tdt-0.6b-v3 (parakeet)"
if !info.capabilities.language_select {
    // Parakeet: transcribes whatever is spoken. `languages` only restricts the
    // language reported in events, which is estimated from the text.
}
```

Parakeet Ultra q6_k is the recommended model (CC-BY-4.0: credit Moondream and
NVIDIA when you ship it). Parakeet TDT 0.6b v3 and the Whisper ggml models
(`tiny` .. `large-v3-turbo`) also load.

| | Whisper | Parakeet (Ultra, TDT v3) |
|---|---|---|
| `languages` | steers decoding | restricts the reported language only |
| Language of an utterance | identified from audio | estimated from the decoded text |
| `context.preceding_text` | used as a prompt | ignored |
| `context.vocabulary` | prompt + decoder bias | decoder bias + spelling correction |
| A language the model lacks | `Error::Unsupported` at `open_session` | same |

## Errors

`vocaret::Error` has one variant per `vocaret_status` (`InvalidConfig`,
`ModelNotFound`, `Overrun`, `Shutdown`, ...). Each carries the core's detail
message, copied on the failing thread right after the call. Codes newer than
this crate become `Error::Unknown { code, message }`. Rust-side problems have
their own variants:
- `InteriorNul`
- `InvalidRequest`
- `Closed`: after `close()`
- `CallbackReentry`

`error.code()`, `error.kind()` and `error.message()` are stable. With `serde`,
an error serializes as `{"kind": "overrun", "code": 23, "message": "..."}` for
forwarding to a UI.

**Backpressure:** with `OverrunPolicy::Reject` (the default), a full buffer
makes `push_audio` return `Error::Overrun` and take nothing. Back off (drain
events, wait a frame) and push the same samples again. With
`OverrunPolicy::DropOldest`, the oldest audio is dropped instead and an
`Event::Overrun { dropped_ms }` is queued.

## Configuration from JSON/TOML

All configs use `#[serde(default)]` and enums use `snake_case`, so a settings
file only lists what it changes:

```json
{ "model_id": "ultra", "languages": ["en", "de"],
  "cleanup": {"fillers": true, "repeats": true, "hygiene": true, "numbers": true},
  "endpoint_open_silence": {"millis": 1500},
  "context": { "vocabulary": ["kubectl", "@reviewer"] } }
```

`commit_pause` and `endpoint_open_silence` are `"default"`, `"off"` or
`{"millis": N}`; `cleanup` is `"default"`, `"off"` or a rule object. The Rust defaults
equal the native `*_init` values, and a test checks this field by field. See
`examples/serde_config.rs`.

## Testing

- **Link-free unit tests:** `cargo test -p vocaret -p vocaret-sys --features no-link --lib --tests`.
- **Against a prebuilt tree:** `VOCARET_LIB_DIR=$PWD/native/dist cargo test --workspace`
  (the path must be absolute).
- **Vendored:** `VOCARET_WHISPER=OFF cargo test --workspace` for a quick
  fake-only build, or plain `cargo test --workspace` for the full build.
- **Fake backend:** the integration tests use the core's fake backend (model
  path `fake:<script>`, no file needed).
- **Real models:** both transcribe `native/tests/samples/a.wav`. Set
  `VOCARET_SKIP_REAL_MODEL=1` to skip them.
  - `parakeet_model_transcribes_speech` uses Parakeet Ultra q6_k
    (`models/ggml-parakeet-ultra-q6_k.bin`, falling back to TDT 0.6b v3 q4_k, or
    `VOCARET_TEST_PARAKEET_MODEL`).
  - `real_model_transcribes_speech` uses Whisper tiny (`models/ggml-tiny.bin` or
    `VOCARET_TEST_MODEL`) with the energy, built-in Silero and Auto VADs. It
    also loads `models/ggml-silero-v6.2.0.bin` as an override if that file is
    present.
