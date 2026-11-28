# Changelog

Notable changes to the native engine, the Rust crates and the npm packages.
Nothing has been published yet; `0.1.0` is the first version intended for
release.

## 0.1.0 (unreleased)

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
- `PARLANCE_TIMINGS=1` prints where each Parakeet decode spends its time.

Faster

- Parakeet decodes reuse their thread pool and encoder scheduler instead of
  creating threads for every graph and a scheduler for every new audio length
  (the token loop is about 16% cheaper; a final decode about 5%).
- On CPUs with performance and efficiency cores the default thread count uses
  the performance cores when they are at least half of what all cores would
  give (6P+8E: 6 threads instead of 8). Unchanged on other CPUs. Not yet
  measured on hybrid hardware.

Fixed

- A model file that was cut short (an interrupted download) could load and
  run on partly zeroed weights when the cut fell inside the last tensor. Both
  backends now refuse it with `PARLANCE_ERR_MODEL_INVALID`.
- On a CPU without the instruction sets a build was compiled for (AVX2, FMA,
  F16C by default) the process died on an illegal instruction.
  `parlance_engine_create` now returns `PARLANCE_ERR_UNSUPPORTED` and names
  what is missing.
- `finish()` never produced `FINISHED`, and the ingest thread spun, when the
  Silero VAD failed during the final flush and the session fell back to the
  energy VAD.
- After dropped input (`PARLANCE_OVERRUN_DROP_OLDEST`) in mid-sentence, speech
  after the gap was glued to the utterance before it; the gap is now long
  enough for the mid-sentence endpoint. The `OVERRUN` event is no longer lost
  when the same round falls back to the energy VAD.
- `parlance_engine_destroy` with a decode in flight queued a spurious
  `ERROR`, a `FINAL` cut down to the committed words and `FINISHED` before
  `poll` reported `PARLANCE_ERR_SHUTDOWN`.
- The level meter could be left showing stale or torn values after
  `finish()` raced a concurrent `push_audio`.
- A tail partial could be cut from beyond the end of the audio window (a word
  whose end time lay past the audio), which is out-of-bounds; words no longer
  settle in the first second of an utterance without the right context the
  stabiliser is documented to need.
- Error paths that are not wrapped (`parlance_session_get_level`) could let an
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

`parlance-cli`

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

- `cmake --install` also installs `bin/parlance-cli` and the licence texts
  (`share/licenses/parlance/`).
- Header documentation: the notify hook can run on the caller's thread inside
  `cancel` and `wake`; `cleanup = 0` is `PARLANCE_CLEANUP_DEFAULT`, which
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

### @parlance/composer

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
- In dark mode the popover ignored `--parlance-pop-*` set on an ancestor.
- The popover closes on Escape, scroll and resize.

### @parlance/mic-button

- Properties assigned before the element was defined (a framework rendering
  the tag before the import ran) were ignored.
- `RibbonRenderer.destroy()` restores the container's `position`.
- `MIC_PRESETS` is frozen.
- README: eight option rows showed the wrong default (unescaped `|` in the
  type column); `setStyle` replaces all three layers.

### Platforms

- macOS arm64 (Metal and CPU-only) and macOS x64 build and pass the native
  tests, the link check and the Rust tests in CI for the first time; so do
  Linux x64 and Windows x64.

### Packaging

- Both npm packages: `default` export condition, `./package.json` export,
  licence files, `prepack` build.
- Third-party notices for the code the native library links.
- A CI check that fails when model weights or large binaries are committed.
