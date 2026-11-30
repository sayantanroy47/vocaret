# Changelog

Notable changes to the native engine, the Rust crates and the npm packages.
`1.0.0` is the first release; nothing was published before it. The entries
below describe it against the development tree it grew from.

## 1.4.0 (2026-11-30)

Voice commands that hear more ways of saying them and fewer instructions
by mistake, speech from a quiet microphone that is no longer lost, and the
tools that measured both. The C header, the crates' API and the packages'
exports are unchanged.

### Changed

- Voice commands no longer take an instruction for an edit. A `Replace` or
  `Delete` whose target starts with an article or a pronoun names a thing,
  not the words to change, and is dictated: "Change the timeout to thirty
  seconds.", "Remove it from the list.", "Lösche die alten Logs.". So is one
  with "in the ..." inside it, and every question ("Can you send it?"). To
  edit such words, say them as written ("Change timeout to deadline.") or
  quote them ("Delete the word the."). Of 520 dictated instructions that use
  the commands' verbs, 107 were taken for commands before and 5 now; the
  remaining ones are sentences that are also natural commands ("Start a new
  paragraph here.").
- Voice commands understand more phrasings: "please" and "bitte" around
  them, "start a new line", "take that back", "remove the previous word",
  "delete that sentence", "turn these into bullets", "number those", "clear
  the whole message", "get rid of the word X", and in German "Lösch das
  letzte Wort", "Entferne den Satz davor", "Nimm das zurück", "Füge einen
  neuen Absatz ein", "Mach das zu einer nummerierten Liste" (a bulleted list
  before). Of 418 phrasings in the test corpus 94 were understood before and
  304 now; on the 154 written to avoid the usual forms, 6 before and 80 now
  (35 before the last round of phrasings, which was drawn from them).
- "New line, please." is a line break, not "Please."; "Next line of the log"
  at the start of an utterance stays prose; "a bullet point per change" is
  not a list item.
- Spoken symbols do not glue onto German verbs: "Tippe slash compact." is
  "Tippe /compact.".
- Quiet input: Silero now hears speech from a far or badly set microphone.
  It gets a copy of the input raised by up to 24 dB; the decoded audio is
  unchanged (`VOCARET_VAD_GAIN=0` turns it off for measurements).
- Playground: a switch for the browser's microphone processing (echo
  cancellation, noise suppression, automatic gain), test clips can be played
  30 or 40 dB quieter, and the voice-command list shows the new phrasings.

### Added

- `vocaret-cli cleanup`: the cleanup stage on text instead of audio. One
  utterance per line in, one JSON line out with the cleaned text and the voice
  command it would report. In the static build only, like `langid`.
- `bench/run_commands.py` and `native/tests/corpus/`: 974 dictated sentences
  that must stay dictation and 418 ways people phrase the voice commands, in
  English and German, with the counts of the current engine recorded in
  `expected.json`. CI fails when a change makes a count worse.
- Larger test sets: `bench/build_fleurs.py` builds 300 utterances per
  language (about 6,500 words each) next to the 40-utterance sets, and can
  download the FLEURS files itself (`--fetch`). `bench/build_noisy.py` makes
  degraded copies: fan noise, other people talking, a low level, a clipped
  input.
- `bench/run_bench.py` reports a 95% interval with every WER and F1 for
  sentence ends, commas and capitals; `bench/compare.py` compares two runs
  file by file and says whether the difference is outside the noise.
- A recorded-voice set: 150 sentences to read (`bench/voice/prompts.txt`:
  technical terms, names, every voice command, self-corrections, spoken
  symbols), a local recorder page (`bench/record.py`) and
  `bench/build_voice.py`, which turns the recordings into a set that
  `run_bench.py` scores for WER, term recall and reported commands.
- `bench/README.md` describes all of it; the results are in
  `native/MEASUREMENTS.md`.

## 1.3.0 (2026-11-30)

### Added

- `@vocaret/mic-button`: `state` also takes the engine's two closing states,
  `finished` and `cancelled`, and shows them as idle, so the state of a
  level from `@vocaret/node` can be passed on as it is
  (`mic.state = level.state`) without a guard and without a console warning.
  The property and the React prop are typed `MicStateInput`; reading `state`
  still returns a `MicState`.

### Changed

- The release workflow runs the browser tests of the packages before
  anything is published.
- The playground splits the transcript with `utf16Offset` from
  `@vocaret/composer`, and the mic-button gallery uses the package's own
  math helpers.

## 1.2.2 (2026-11-30)

A cleanup release. The C header, the crates' public items and the packages'
exports are unchanged.

### Removed

- Native: functions, fields and constants that nothing used any more, among
  them stabiliser and cleanup helpers that only the tests still called. The
  vocabulary start-of-term boost is defined once for both decoders.
- `@vocaret/mic-button`: the retired aura and halo renderers (never built or
  published) and the helpers only they used.
- Rust: an unreachable fallback in the session configuration and two lint
  exemptions that hid nothing.

### Changed

- Native: on a Parakeet session with more than one language, a partial reads
  the language from its words once instead of twice.
- Rust: the error for a native library with another ABI version says which
  library to use, and the sample-rate mismatch of `transcribe` says how to
  resolve it.

### Fixed

- Docs: the crate's test command passes an absolute `VOCARET_LIB_DIR` (a
  relative one is refused), its link to INTEGRATION.md works on crates.io,
  and the `<vocaret-mic>` quick start shows the level and event wiring as
  `@vocaret/node` delivers them.
- `regen-bindings.ps1` takes `bindgen` from `PATH` only.

## 1.2.1 (2026-11-29)

### Fixed

- Native: when the Silero voice-activity model fails while a session runs,
  the session falls back to the energy detector within the same round. At a
  `flush()` point the last few milliseconds before the point could otherwise
  end up in the next utterance.
- `@vocaret/composer`: a correction spoken after a voice command ("Meet on
  Tuesday." / "New line." / "No wait, Wednesday.") left stray characters in
  the draft; the committed sentence is now corrected in place. The caret no
  longer jumps back to the dictated text on every event once the user has
  put it somewhere else. A textarea moved to another container or into a
  shadow root keeps correct clipping and its underlines, and its popover
  closes when it leaves the document.
- Rust: a session whose last handle was dropped inside a log callback (or
  another session's waker) stayed open for the life of the process, and a
  thread parked in a blocking poll was not released by a `close()` made
  there. Both now happen at the next API call outside a callback. Dropping
  or closing inside a model-load callback takes effect at once.

### Changed

- `vocaret.h` states that the number of queued events is capped, not their
  size: an event carries the transcript of its whole generation.

## 1.2.0 (2026-11-29)

### Added

- `@vocaret/node`: `install()` and the `npx @vocaret/node install` command
  download the engine build for a platform from the matching GitHub release
  and a Parakeet model, check both against their SHA-256 and unpack them.
  `Engine` and `transcribeFile` then find them without a `cli` or `model`
  option (`new Engine()`), also through `VOCARET_MODEL` and a `dir` option.
  `install()` takes your own model as `{ url, sha256 }`, a `mirror` for the
  release archives, another `platform`/`arch`, and reports progress.
  `npx @vocaret/node transcribe file.wav` checks an installation.
- `@vocaret/node`: a `rejected` listener for calls the session refused (a
  `flush()` while the take is finishing, for example), named values for the
  numeric event fields (`Command`, `Join`, `WordFlag`), and
  `splitTranscript(event)`, which returns the settled text and the live tail.
- The playground: a model list with Parakeet first, a microphone list, Esc
  (or the Cancel button) to cancel a take, a download button when the engine
  or the model is missing, and "copy JSON" for the events of a take.
- Rust: `SessionConfig::with_endpoint_silence_ms`,
  `with_endpoint_open_silence`, `with_initial_language` and `with_quality`;
  `EngineConfig::with_log_handler` and `with_max_parallel_decodes`. `Events`
  implements `FusedStream`. `abi_version()`, `version()`, `build_info()` and
  `status_string()` now appear in the documentation on docs.rs.
- `npm run release -- <version> --push` does the whole release: versions,
  the changelog heading (from `## Unreleased`), commit, tag and push. The
  release workflow downloads the published archives through `@vocaret/node`
  on Windows, Linux and macOS and runs the engine before anything is staged
  on npm. `npm run check` runs typecheck, tests and build.

### Fixed

- Native: one `push_audio` call larger than the whole input buffer, under
  `DROP_OLDEST`, could let a `flush()` point or the gap it left be applied in
  the wrong place relative to audio that was still buffered.
- Native: `vocaret_engine_destroy` could wait for a whole decode when it ran
  at the moment a worker had picked a job but not yet started it.
- Native: a failed phrase commit could put one event more than
  `max_queued_events` in the queue.
- Run-time dispatch on Windows: when the engine libraries are not next to the
  loader, the last attempt no longer searches the current directory or
  `PATH` (use `VOCARET_LIBRARY_DIR` for another location).
- `vocaret-cli stream`: a command the session refused was dropped without a
  word, so a host waiting for `flushed` or `finished` waited for ever; it is
  now answered with a `rejected` line. A reset sent by the host right after
  `finished` could be followed by the CLI's own reset, which discarded the
  take that had just begun. A frame that is not valid input now ends the
  process with status 2 after finishing the take, instead of status 0.
- `@vocaret/node`: the last lines the engine wrote could be lost when the
  process ended (`transcribeFile` then failed although the engine had
  succeeded). A vocabulary over the engine's limits (1000 terms, 256 bytes
  each) made the engine refuse the whole context; the extra terms are now
  left out. `transcribeFile` reports every failure as an `EngineStartError`.
- `@vocaret/composer`: `cancelled` left the text of the cancelled take in the
  textarea; it is removed, with the undo steps that would have brought it
  back. `startTake()` called before the previous take had finished wrote that
  take's last text a second time; the new take now begins when the previous
  one ends.
- `@vocaret/mic-button`: `disabled="false"` (what React 18 writes for a false
  prop) disabled the button. Setting `level` to `null` kept the last level on
  screen.
- Rust: `TranscribeResponse::text` and `utterances` kept a final that a
  spoken correction had replaced, so the corrected sentence appeared twice.
  A relative `VOCARET_LIB_DIR` was looked up inside the crate's sources; it
  is now refused with a message that says how to set it. Unpacking a newer
  library over the same directory rebuilds the crate. Doc comments and README
  examples that did not render (`<pause>`, hidden rustdoc lines) are fixed.

### Changed

- `@vocaret/node`: `EngineOptions.model` is optional. The `exit` listener
  runs after the engine's last output has been delivered.
- `npm run release -- <version>` now also commits and tags; the old
  behaviour (write the files only) is `--files-only`.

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
