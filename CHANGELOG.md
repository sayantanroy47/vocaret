# Changelog

Notable changes to the native engine, the Rust crates and the npm packages.
`1.0.0` is the first release; nothing was published before it. The entries
below describe it against the development tree it grew from.

## 1.1.0 (2026-11-29)

Everything is now released together under one version: the native library,
the crates and the npm packages.

### Added

- `@vocaret/node`: runs the engine from Node or an Electron main process. It
  starts the prebuilt `vocaret-cli` and gives a typed session: `pushAudio`,
  `setContext`, `finish`, `flush`, `cancel`, `reset`, and `event`, `level`,
  `log` and `exit` listeners; `transcribeFile` for one recording. No native
  addon.
- `npm run setup`: downloads the prebuilt engine for this platform from the
  latest release and a public Parakeet model, each checked against its
  SHA-256. `npm run playground` then runs without a compiler.
- The playground (`apps/playground`, before: `apps/demo`): hands-free and
  push-to-talk modes, German, every engine event with timings, the Node and
  Rust code for the chosen settings, and a message that says what to do when
  the engine or the model is missing or the engine stops.
- Rust: builder methods on the configs. `SessionConfig::with_sample_rate`,
  `with_languages`, `with_vocabulary`, `with_context`, `with_cleanup`,
  `with_word_details`, `with_partials`, `with_vad_mode`,
  `with_overrun_policy` and `push_to_talk`; `EngineConfig::with_num_threads`
  and `with_memory_budget`; `ModelConfig::with_warmup`.
- One release workflow started by a version tag, and `npm run release --
  <version>`, which writes the version to every manifest. It replaces the two
  manual workflows.

### Fixed

- Native: a FINAL whose publish failed (out of memory) arrived with
  `VOCARET_JOIN_FIRST` and an empty `transcript`, which blanked the take in a
  host that displays the transcript. It now has `VOCARET_JOIN_NONE` and the
  transcript as it was.
- Native: the last reference to a closed session could be released while the
  scheduler lock was held, which stalled every other session for as long as
  freeing its buffers (and possibly its model) took.
- `vocaret-cli stream`: audio sent after `F` (finish) while the last final
  was still decoding was dropped, so the next take lost its beginning; a take
  started in that window could also be left without its last final when
  stdin closed.
- `@vocaret/composer`: choosing a suggestion while the take was still live
  was undone, or left stray characters, when the next event arrived. A
  composer destroyed during an IME composition stopped writing to its
  textarea if it was used again.
- Rust: `CommandKind::default()` (and so `Command::default()`) was `NewLine`;
  it is now `Unknown(0)`, which is no command. `SessionConfig::languages`
  entries are trimmed, and an entry that is empty or holds several codes
  (`"en,de"`) is an `InvalidRequest` instead of being passed on.
  `Events::session()` could hand out a handle to a session that was closing.

### Changed

- `vocaret.h` states the valid range of every session setting, the limits on
  the vocabulary and the preceding text, the default vocabulary boost, and
  what a push that runs concurrently with `finish`, `reset` or `cancel` does.
  No field or function changed; the ABI version is still 1.
- `native/README.md` is the reference; the measurements moved to
  `native/MEASUREMENTS.md`. The test `test_pass2` is now `test_engine`.

## 1.0.0 (2026-11-29)

### Name

The project is now Vocaret; it was Parlance while unreleased, and that name
was taken on npm. Nothing was published under the old name, so there is no
compatibility layer: the C functions and types are `vocaret_*` (header
`vocaret.h`, macros `VOCARET_*`), the crates are `vocaret` and `vocaret-sys`,
the npm packages are `@vocaret/mic-button` and `@vocaret/composer`, the
element is `<vocaret-mic>` (class `VocaretMicElement`, CSS custom properties
`--vocaret-mic-*`), environment variables are `VOCARET_*`, the tool is
`vocaret-cli`, and an install tree lists its libraries in
`lib/vocaret-link.txt`.

### Native engine

Added

- Run-time SIMD dispatch (`native/dispatch`): the engine built for AVX2 and
  for SSE4.2 as self-contained shared libraries, and a loader a host links in
  place of the engine. The loader picks a library from the CPU on the first
  call, so one distribution starts on every x86-64 machine. The Rust crates
  work through it unchanged.
- A fuzzer (`native/tests/test_fuzz.cpp`): seeded random input for the text
  helpers, the cleanup rules, vocabulary correction, the stabiliser, the
  resampler, every struct-size check and session call sequences. Part of
  ctest; CI repeats it under ASan and UBSan with a changing seed.
- `VOCARET_TIMINGS=1` prints where each Parakeet decode spends its time.
- "Final now": `vocaret_session_flush` (`Session::flush` in Rust, `U` in
  `vocaret-cli stream`). The utterance in progress ends at the audio pushed
  so far and its FINAL comes without the endpoint wait, for a push-to-talk
  release or a send button. Every call is answered by a new `FLUSHED` event
  (`Event::Flushed`), also when nothing was being said. The session keeps
  listening in the same generation, so the transcript, the utterance ids and
  the language continue, which `finish` + `reset` would discard.

Faster

- Parakeet decodes reuse their thread pool and encoder scheduler instead of
  creating threads for every graph and a scheduler for every new audio length
  (the token loop is about 16% cheaper; a final decode about 5%).
- On CPUs with performance and efficiency cores the default thread count uses
  the performance cores when they are at least half of what all cores would
  give (6P+8E: 6 threads instead of 8). Unchanged on other CPUs. Not yet
  measured on hybrid hardware.

Fixed

- A session could stop for good with `VOCARET_OVERRUN_REJECT`: every push
  refused with `VOCARET_ERR_OVERRUN` and no event ever arriving. It needed
  the input buffer to be full at the moment the ingest thread resumed after
  waiting for event room or for a decode worker, with no decode pending; the
  thread then never looked at the buffer again. Seen under CPU load with a
  caller that pushes faster than real time (a file, `Session::transcribe`).
- The event queue could exceed `max_queued_events` by up to three events when
  a decode was scheduled at the moment the ingest thread queued events.
- A model file that was cut short (an interrupted download) could load and
  run on partly zeroed weights when the cut fell inside the last tensor. Both
  backends now refuse it with `VOCARET_ERR_MODEL_INVALID`.
- On a CPU without the instruction sets a build was compiled for (AVX2, FMA,
  F16C by default) the process died on an illegal instruction.
  `vocaret_engine_create` now returns `VOCARET_ERR_UNSUPPORTED` and names
  what is missing.
- `finish()` never produced `FINISHED`, and the ingest thread spun, when the
  Silero VAD failed during the final flush and the session fell back to the
  energy VAD.
- After dropped input (`VOCARET_OVERRUN_DROP_OLDEST`) in mid-sentence, speech
  after the gap was glued to the utterance before it; the gap is now long
  enough for the mid-sentence endpoint. The `OVERRUN` event is no longer lost
  when the same round falls back to the energy VAD.
- `vocaret_engine_destroy` with a decode in flight queued a spurious
  `ERROR`, a `FINAL` cut down to the committed words and `FINISHED` before
  `poll` reported `VOCARET_ERR_SHUTDOWN`.
- The level meter could be left showing stale or torn values after
  `finish()` raced a concurrent `push_audio`.
- A tail partial could be cut from beyond the end of the audio window (a word
  whose end time lay past the audio), which is out-of-bounds; words no longer
  settle in the first second of an utterance without the right context the
  stabiliser is documented to need.
- Error paths that are not wrapped (`vocaret_session_get_level`) could let an
  allocation failure cross the C boundary; a failed queue insert could leave a
  session that was never ingested again.
- The language guess read past an empty score list when given no languages
  (not reachable through the public API; found by the fuzzer).

Text cleanup (on by default)

- "I meant", "correction" and "oops" (German: "Korrektur") deleted the words
  before them whenever they were said: "That's not what I meant to say."
  became "That's to say.", and "I sent a correction. The team agreed." lost
  its first sentence. They are now weak cues: a correction only after a pause
  and before a repair that parallels what it replaces. An utterance that
  starts with one no longer replaces the previous final.
- "Ask Bob, no wait, Alice Smith." became "Alice Smith."; the replaced words
  are now the ones that parallel the repair.
- The single letter "m" was removed as a filler ("5 m long").
- "minus" before an ordinary word became a flag ("revenue -costs").
- "next line," followed by a clause became a line break.
- A vocabulary term replaced its word together with brackets and quotes
  around it; `C++` and `C#` in the vocabulary rewrote every "C".

`vocaret-cli`

- Exit status 4 when a decode reported an error; `langid` reports unreadable
  files in its exit status.
- Arguments are UTF-8 on Windows (model and audio paths with characters
  outside the ANSI code page failed to open); console output is UTF-8.
- Numeric options reject non-numbers instead of reading them as 0.
- `stream`: the last utterance is finished when stdin ends without `F`;
  dropped audio is reported; JSON lines end in `\n` on Windows.
- WAV: streamed files with a zero data length are read to the end; NaN and
  infinite float samples are zeroed.

Changed

- `cmake --install` also installs `bin/vocaret-cli` and the licence texts
  (`share/licenses/vocaret/`).
- Header documentation: the notify hook can run on the caller's thread inside
  `cancel` and `wake`; `cleanup = 0` is `VOCARET_CLEANUP_DEFAULT`, which
  includes voice commands.

### Rust crates

- `Engine::new` checks the ABI version of the linked library.
- `Engine::is_alive` and `Debug` no longer block while another thread shuts
  the engine down (a log callback using them deadlocked the shutdown).
- A polled event is no longer referenced past its allocation when the linked
  library is older than the bindings; the error message of a failed poll is
  no longer overwritten before it is read.
- A panic payload whose `Drop` panics can no longer unwind out of a callback.
- Licence metadata is `Apache-2.0`, matching the repository; crate metadata
  and a packaging step for the native sources were added.

### @vocaret/composer

- Dictation went to the end of the text, not to the caret, unless the user had
  clicked or typed in the textarea since the page loaded or since the previous
  take.
- "Scratch that" after dictating over a selection did not bring the selection
  back.
- "New line" in the middle of text left a space at the start of the new line.
- "Replace it with ..." could rewrite a different short word that only sounds
  alike ("at").
- Text was duplicated when the engine changed the capitalisation of words it
  had already committed.
- In dark mode the popover ignored `--vocaret-pop-*` set on an ancestor.
- The popover closes on Escape, scroll and resize.

Added

- `commands` option (`true`, `false`, or a list of `Command` values): a
  command that is not enabled is dictated as text instead of applied.
- Suggestions work from the keyboard: Ctrl+. (Cmd+. on macOS, configurable)
  opens the menu for the underlined word at the caret; arrow keys, Enter,
  Escape. The popover flips, clamps to the viewport and follows the word.
- Nothing is written to the textarea during an IME composition; the user's
  text and dictation are merged when it ends.
- The not-yet-final tail of live text is marked (`liveTail`, on by default;
  `Draft.liveRange()` for other editors).
- Works inside a shadow root; underline measurement is cached; all strings
  are localisable (`labels`); every class and custom property is documented.
- "Scratch that" no longer restores text over a draft the host has cleared;
  sentence commands know `。！？`; targets in scripts without letter case
  can be found.
- Real-browser tests (Chrome through Playwright), also in CI.

### @vocaret/mic-button

- Properties assigned before the element was defined (a framework rendering
  the tag before the import ran) were ignored.
- `RibbonRenderer.destroy()` restores the container's `position`.
- `MIC_PRESETS` is frozen.
- README: eight option rows showed the wrong default (unescaped `|` in the
  type column); `setStyle` replaces all three layers.

Changed

- `toggle` no longer bubbles (it shares its name with the native event of
  `<details>` and popovers, so ancestor listeners fired on every click):
  listen on the element. Its `detail` gains `on`, true when the click asks
  to start; `MicToggleEvent` and typed listeners are exported.

Added

- State changes are announced to screen readers (start, transcribing, stop,
  error; not every pause), and every string is localisable (`labels`).
- Forced colours (high contrast) draw in system colours; reduced motion gets
  a static pill and a sleeping animation loop.
- Colour options accept `var(--x)`, `currentColor` and any CSS colour.
- The canvas is sized to what is drawn (a closed button no longer holds the
  open pill's backing store); visual buffers reset when a take starts.
- JSX typings (`@vocaret/mic-button/react`) and a `custom-elements.json`
  manifest.
- Bars and meter keep full-width segments in a centred pill (they collapsed
  to hairlines); assorted visual polish.
- Real-browser tests (Chrome through Playwright), also in CI.

### Platforms

- macOS arm64 (Metal and CPU-only) and macOS x64 build and pass the native
  tests, the link check and the Rust tests in CI for the first time; so do
  Linux x64 and Windows x64.

### Packaging

- Both npm packages: `default` export condition, `./package.json` export,
  licence files, `prepack` build.
- Third-party notices for the code the native library links.
- A CI check that fails when model weights or large binaries are committed.
