# Vocaret native core

Streaming speech-to-text for chat composers: a C ABI (`include/vocaret.h`)
over a C++17 implementation on ggml (from whisper.cpp v1.9.6, commit
`96ec4d98`), with two backends: Parakeet TDT 0.6B v3, which the engine is
tuned for, and Whisper.
The host pushes PCM it captured itself and pulls events: partial text while
the user speaks, final text at each endpoint. The library never opens an
audio device, has no async runtime and never blocks the caller on inference.

```
native/
  include/vocaret.h        the ABI contract (source of truth)
  CMakeLists.txt            builds libvocaret + whisper.cpp/ggml (static)
  cmake/                    link-manifest generator, TSan compat header
  src/                      implementation (see "Layout" below)
  tools/vocaret-cli/       CLI: transcribe WAV files, or one live session over stdin/stdout
  tools/link-check/         plain-C consumer built only from vocaret-link.txt
  tools/linux-check.sh      g++ builds: release, TSan, ASan+UBSan
  tests/                    CTest executables (fake backend + real models)
  third_party_src/parakeet/ Parakeet TDT runtime vendored from whisper.cpp (MIT)
  patches/ggml/             ggml threadpool fix (MIT, transcribe.cpp), applied at configure time
  tools/convert/            Parakeet GGUF -> ggml converter (Parakeet Ultra), see its README
```

## Backends

**Recommended model: Parakeet Ultra q6_k** (`models/ggml-parakeet-ultra-q6_k.bin`,
573 MB). It is Moondream's post-training of NVIDIA's parakeet-tdt-0.6b-v3
(same architecture, tokenizer and frontend), released under CC-BY-4.0:
attribution is required (e.g. "Speech recognition: Parakeet Ultra by
Moondream, based on NVIDIA Parakeet TDT 0.6B v3, CC-BY-4.0") and changes must
be indicated (converted to ggml, quantised). The file is produced from
Moondream's GGUF release with `tools/convert` (tensor mapping derived and
proven by value, see its README) and whisper.cpp's `parakeet-quantize` (from
an f32 conversion). q6_k is as accurate as q8_0 within noise and 28% faster
(see [MEASUREMENTS.md](MEASUREMENTS.md#parakeet-ultra)); q8_0 stays usable. Whisper remains an optional
backend for other languages and for comparison.

`vocaret_engine_load_model` picks the backend from the file's header (not
its name); a file that is neither -> `MODEL_INVALID`.

| family | model files | runtime | languages | `capabilities` |
|---|---|---|---|---|
| `whisper` | whisper.cpp `ggml-*.bin` (tiny .. large-v3-turbo, quantised) | whisper.cpp v1.9.6 | 99 (`.en` models: `en`) | LANGUAGE_SELECT, LANGUAGE_DETECT (multilingual), PROMPT, VOCAB_BIAS |
| `parakeet` | `ggml-parakeet-ultra-{q6_k,q8_0,q5_k,q4_k,f16}.bin` (product: q6_k), `ggml-parakeet-tdt-0.6b-v3-*.bin` | Parakeet code of the same whisper.cpp tree, vendored | bg cs da de el en es et fi fr hr hu it lt lv mt nl pl pt ro ru sk sl sv uk | VOCAB_BIAS |
| `fake` | `fake:...` | FakeBackend | any | as whisper; `transducer=1`: as parakeet |

`vocaret_model_info.family` names the backend and `.capabilities` holds
`VOCARET_MODEL_CAP_*` (`type` is e.g. `parakeet-tdt-0.6b-v3`). The engine branches on these capabilities, not on
the family, so the session API is the same for both: languages, vocabulary,
partials, commits, word details, guard, cancel. What differs for Parakeet:

- **No language selection or identification.** The model transcribes
  whatever European language is spoken. `languages`/`initial_language` are
  still validated (every entry must be one of the 25 above, else
  `UNSUPPORTED`, the same status as a non-`en` code on an English-only
  whisper model) and restrict the *reported* language: with one entry that
  entry is reported (confidence 1); with several, the language is estimated
  from the decoded text of each PARTIAL and FINAL by counting frequent
  function words (lists for en, de, fr, es, it, nl; umlauts and ß also count
  for de; `src/langguess.cpp`), restricted to the allow-list, confidence
  <= 0.9. When the text is inconclusive (short, or a language without a
  list) the previous utterance's language (first: `initial_language`) is
  kept with confidence 0. There is no language pre-pass, no re-decode in another
  language and no runner-up retry. Every utterance is decoded on its own
  (the model drops one language when a single decode spans a German and an
  English sentence: 26.4% WER on the switch set when decoded that way), so
  a language switch at an utterance boundary is handled; a switch inside one
  utterance gets one label.
- **No prompt.** `preceding_text` and committed text are not fed to the
  model. The vocabulary works through shallow fusion plus correction (below).
- **No elastic context; a small search only with a vocabulary.** Quality
  presets run greedy TDT; with a vocabulary, COMMIT/FINAL decodes run a TDT
  beam of 2 (partials stay greedy). The encoder sees exactly the window (no
  30 s padding).
- **Not hallucination-prone.** The whole-utterance hallucination-line check
  (subtitle boilerplate) and the words-per-second bound (aimed at whisper
  continuing its prompt) are skipped; the generic guards (VAD gating, no
  decode without speech, n-gram loops, trailing echo, crammed low-confidence
  tail) stay on.

**Parakeet vocabulary.** (a) Shallow fusion in the greedy TDT loop, through
a logits-filter hook in the vendored code: the terms, spelled as
SentencePiece text ("▁Pull▁Request") in a few surface forms (as given,
lower-case, capitalised, hyphenated), form a byte trie; at every step the
decoded text since each recent word start is matched against it, and every
piece that continues a term gets `+B`, the blank (end of word) gets `+B`
where a term is complete, word-internal pieces that would extend a complete
term (or finish it and run on: "Dockerfil" + "er") get `-B`, and pieces
that start a term `+0.35 x vocabulary_boost`. `B = 2 x vocabulary_boost`
(default 2.0 -> 4): the joint network needs about twice the boost of
whisper's decoder for the same effect on bench/data/mixed, so
`vocabulary_boost` keeps one meaning across backends. Matching on text, not
on one tokenisation per term, keeps any segmentation the model picks on the
path. (b) After decoding, word n-grams (1..3) spelled
close to a term (edit-distance similarity >= 0.72 / 0.82 / 0.92 for mean
word confidence < 0.6 / < 0.85 / higher; terms under 5 letters only exactly)
are replaced by the term (`src/vocabfix.cpp`); replaced and matching words
get `VOCARET_WORD_FLAG_VOCABULARY`. `vocabulary_boost < 0` (whisper:
"prompt only") means correction only. Measurements:
[MEASUREMENTS.md](MEASUREMENTS.md#parakeet-tdt-06b-v3).

**Threads.** The encoder runs with `num_threads`; the per-token prediction
and joint graphs are tiny and run with `min(num_threads, 2)` threads (more
only spin in ggml's barrier). Abort: the vendored code hands the abort
callback to the encoder graph, so a cancel stops a running encoder between
graph nodes (whisper finishes its encoder pass first, see "Abort latency"),
and it is checked after every prediction/joint step.

**Licence.** The Parakeet TDT 0.6B v3 weights are NVIDIA's, released under
CC-BY-4.0: an application that ships or downloads them must give
attribution (e.g. "Speech recognition: NVIDIA Parakeet TDT 0.6B v3,
CC-BY-4.0") and indicate changes (the ggml conversion/quantisation). The
vendored runtime (`third_party_src/parakeet`, from whisper.cpp) is MIT; its
LICENSE file sits next to it. Local changes are marked `VOCARET:` (logits
filter callback, `n_threads_decode`, abortable encoder graph); nothing in
`third_party/whisper.cpp` is patched.

## Building

whisper.cpp is taken from `-DVOCARET_WHISPER_DIR=...`, else
`third_party/whisper.cpp` if present, else fetched with FetchContent at the
pinned commit. CMake >= 3.16 (3.22 tested on Ubuntu 22.04, 4.4 on Windows).

**Windows (MSVC 19.40 + Ninja), in an "x64 Native Tools Command Prompt":**

```bat
cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native/build
ctest --test-dir native/build --output-on-failure
cmake --install native/build --prefix native/dist
```

**Linux (g++ >= 11 or clang):**

```sh
cmake -S native -B build -DCMAKE_BUILD_TYPE=Release   # any generator
cmake --build build -j && (cd build && ctest --output-on-failure)
cmake --install build --prefix dist
native/tools/linux-check.sh all     # release + TSan + ASan/UBSan into ~/vocaret-build
```

**macOS:** same as Linux. On Apple arm64 `VOCARET_GPU` defaults to `metal`;
ggml then also links Accelerate/Metal frameworks (listed in the manifest).
Not tested on this machine.

### Options

| option | default | meaning |
|---|---|---|
| `VOCARET_WHISPER` | `ON` | `OFF` builds the FakeBackend only (no whisper.cpp sources needed; no Parakeet either) |
| `VOCARET_PARAKEET` | `ON` | `OFF` leaves out the Parakeet backend (`static:vocaret_parakeet` disappears from the manifest; Parakeet files then fail to load with `UNSUPPORTED`) |
| `VOCARET_BUILD_TESTS` | `ON` (top level) | build `tests/` |
| `VOCARET_BUILD_CLI` | `ON` (top level) | build `vocaret-cli` |
| `VOCARET_MSVC_STATIC_CRT` | `OFF` | `OFF` = `/MD`, `ON` = `/MT`; applied to whisper/ggml too. The non-debug CRT is used in every configuration (Rust never links the debug CRT) |
| `VOCARET_X86_BASELINE` | `avx2` | `avx2` (AVX2+FMA+F16C), `avx` (AVX), `sse4` (SSE4.2). `GGML_NATIVE` is forced off |
| `VOCARET_GPU` | `off` (`metal` on Apple arm64) | `off`, `vulkan`, `cuda`, `metal`: compiles that ggml backend in. Only `off` is tested |
| `VOCARET_WHISPER_DIR` | empty | external whisper.cpp tree |
| `VOCARET_SANITIZE` | empty | `thread` or `address` (address+undefined) for our targets (gcc/clang) |
| `CMAKE_INSTALL_LIBDIR` / `INCLUDEDIR` | `lib` / `include` | install layout |

Forced for whisper/ggml: `BUILD_SHARED_LIBS=OFF`, examples/tests/server off,
`GGML_OPENMP=OFF` (no vcomp/libgomp: we own the threads), `GGML_NATIVE=OFF`,
`GGML_BACKEND_DL=OFF`, AVX-512/AMX/VNNI/BMI2 off. Their own `install()` rules
are suppressed so the install tree holds exactly what the manifest names.

## Install tree and link manifest

```
dist/include/vocaret.h
dist/lib/vocaret.lib vocaret_parakeet.lib whisper.lib ggml.lib ggml-cpu.lib ggml-base.lib   (lib*.a on Unix)
dist/lib/vocaret-link.txt
dist/bin/vocaret-cli(.exe)                                    (with VOCARET_BUILD_CLI)
dist/share/licenses/vocaret/LICENSE NOTICE THIRD_PARTY_NOTICES.md
```

Ship `share/licenses/vocaret/` with anything that contains the library: the
archives include whisper.cpp/ggml, the Parakeet runtime and the Silero VAD
model, whose MIT licences require their notices to be kept.

**Which CPUs a build runs on.** The whisper.cpp/ggml objects are compiled for
`VOCARET_X86_BASELINE` and use those instructions unconditionally. The
default, `avx2`, needs AVX2, FMA and F16C (Intel Haswell 2013 or later, AMD
Zen or later; many Pentium, Celeron and Atom laptop CPUs up to about 2020
lack AVX altogether). On a CPU without them `vocaret_engine_create` returns
`VOCARET_ERR_UNSUPPORTED` and the last error names the missing instruction
sets, instead of the process dying on an illegal instruction. For one
distribution that starts everywhere, use the dispatch build below.

## Run-time SIMD dispatch

`native/dispatch/` builds a second kind of install tree: the engine once per
instruction set, each as a self-contained shared library, and a small loader
that a host links in place of the engine.

```sh
cmake -S native/dispatch -B native/build-dispatch -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native/build-dispatch
ctest --test-dir native/build-dispatch --output-on-failure
cmake --install native/build-dispatch --prefix native/dist-dispatch
```

```
dist-dispatch/include/vocaret.h
dist-dispatch/lib/vocaret.lib          the loader: plain C, about 50 KB (libvocaret.a on Unix)
dist-dispatch/lib/vocaret-link.txt     static:vocaret (plus pthread and dl on Linux)
dist-dispatch/bin/vocaret-avx2.dll     the engine for AVX2 + FMA + F16C   (Unix: lib/libvocaret-avx2.so)
dist-dispatch/bin/vocaret-sse4.dll     the engine for SSE4.2              (Unix: lib/libvocaret-sse4.so)
dist-dispatch/bin/vocaret-cli(.exe)    linked against the loader (no `langid`, no `cleanup`)
dist-dispatch/share/licenses/vocaret/
```

The loader (`dispatch/vocaret_dispatch.c`) implements every function of
`vocaret.h`. On the first call it reads the CPU's features, loads
`vocaret-avx2` if the CPU and the operating system support it and
`vocaret-sse4` otherwise, and from then on forwards each call through one
table of function pointers. A host changes nothing in its code: it links the
loader exactly as it would link the static engine (the Rust crates work
unchanged with `VOCARET_LIB_DIR=dist-dispatch`) and ships the two engine
libraries.

Where the engine libraries are looked for, in order: the directory in the
environment variable `VOCARET_LIBRARY_DIR` (a host can set it in its own
process before the first call); the directory of the executable or shared
library that contains the loader, and its sibling `../lib`; the system's own
search path (on Windows: the application directory, the system directory and
directories added with `AddDllDirectory`, but not the current directory or
`PATH`). `VOCARET_DISPATCH_BASELINE=avx2|sse4` forces one (support,
tests). `vocaret_build_info()` reports the library in use ("x86 baseline
avx2"). If none can be loaded nothing crashes: `vocaret_engine_create`
returns `VOCARET_ERR_UNSUPPORTED` and `vocaret_last_error_message()` lists
each file tried and why it failed.

Why shared libraries and not one binary with both code paths: ggml has no
symbol namespace, and C++ template code compiled with AVX2 in one variant
would be merged by the linker with the same template compiled without it in
the other, so an old CPU could still run into AVX2 instructions. A shared
library keeps each variant's copy private (each exports exactly one symbol,
`vocaret_variant_get`).

**What the SSE4.2 library is for.** It makes the product start and work on
CPUs without AVX2; it does not make them fast. Measured on the same machine
with the recommended model (i7-9700K, 4 threads): a 7.2 s utterance decodes
in 0.65 s with AVX2 and in 11.5 s with SSE4.2 (the quantised matrix kernels
have no SSE path and run as scalar code), with identical text. On such a CPU
live dictation will lag; a host can read `vocaret_build_info()` and say so.

x86-64 only: Apple Silicon and other Arm targets have one instruction set and
use the static tree.

`lib/vocaret-link.txt`, one directive per line, in link order:

```
cxx:<libstdc++|libc++|msvc>   first line: the C++ runtime the archives need
crt:<md|mt|none>              second line: MSVC C runtime the archives use (/MD, /MT); none elsewhere
static:<name>                 lib/<name>.lib or lib/lib<name>.a, no prefix/extension
search:<absolute dir>         add to the library search path; precedes the system: lines that need it
system:<name>                 system library (-l<name> / <name>.lib)
framework:<name>              Apple framework
```

A consumer must reject a manifest whose `crt:` does not match its own C
runtime (Rust's MSVC target uses `md` unless `+crt-static`, which needs
`VOCARET_MSVC_STATIC_CRT=ON`). `search:` appears when a dependency is an
absolute library path (Vulkan SDK, CUDA, Homebrew) or an imported target; for
imported targets the location for the active configuration
(`IMPORTED_LOCATION_<CONFIG>`) is preferred over the generic one.

It is generated at configure time by walking the real `LINK_LIBRARIES` /
`INTERFACE_LINK_LIBRARIES` of the `vocaret` target (cmake/VocaretLinkManifest.cmake),
so GPU options, Threads, `m`, `dl`, Accelerate etc. appear automatically.
Two platform facts are added explicitly because no target declares them:
`system:pthread` on non-Apple Unix (glibc >= 2.34 folds it into libc, so
`Threads::Threads` can be empty) and `system:advapi32` on Windows (ggml-cpu
reads the CPU name from the registry). Windows/MSVC today:

```
cxx:msvc
crt:md
static:vocaret
static:vocaret_parakeet
static:whisper
static:ggml
static:ggml-cpu
static:ggml-base
system:advapi32
```

Linux/g++ 11 (Ubuntu 22.04):

```
cxx:libstdc++
crt:none
static:vocaret
static:vocaret_parakeet
static:whisper
static:ggml
static:ggml-cpu
static:ggml-base
system:m
system:dl
system:pthread
```

`tools/link-check` proves the file is complete: it builds a plain C program
(linked as C, so no implicit C++ runtime) from the install tree using only
these directives, also with `CMAKE_C_STANDARD_LIBRARIES=""` on MSVC, and runs
a fake and a real session.

## Layout

```
c_api.cpp        every exported function: validate -> call -> exceptions to statuses
engine.*         workers, ingest thread, loader threads, model registry, scheduling, accounting
session.*        public session operations, event queue, notify hook, level snapshot
ingest.cpp       resample -> VAD -> endpointing -> decode requests (ingest thread)
decode.cpp       scheduling, quality/language strategy, guard, stabilisation, commit trimming
backend.h        Backend interface + capabilities; backend_whisper.cpp, backend_parakeet.cpp, backend_fake.cpp
langguess.*      language estimate from decoded text (backends without language ID)
vocabfix.*       post-hoc vocabulary correction (backends without a prompt)
cleanup.*        cleanup stage: fillers, repeats, hygiene, self-correction, spoken
                 symbols; opt-in spoken punctuation / numbers (en, de)
resampler.*      streaming Kaiser-windowed sinc resampler (any rate -> 16 kHz)
vad.*            energy/spectral VAD; Silero via whisper_vad_* (one context per session)
level.*          RMS/peak/8 bands + wait-free seqlock snapshot
stabilizer.*     agreement-gated partials
text.*           words, normalisation, CJK-aware segmentation
hallucinations.* known hallucination lines (one table) + repetition-loop cutter
log.*            log routing (whisper/ggml trampoline), memory capture
events.*         single-allocation vocaret_event objects
```

## Guarantees as implemented

**Threads owned.** Exactly `max_parallel_decodes` decode workers, one ingest
thread, one loader thread per in-flight `load_model_async`. Each decode runs
whisper with `num_threads` compute threads (ggml creates and joins them per
graph; beam-search sampling in whisper also uses at most `num_threads`);
Parakeet runs its encoder with `num_threads` and its per-token graphs with
`min(num_threads, 2)`. The
Silero VAD runs on the ingest thread with 1 thread. No other threads.

**Never blocking.** `push_audio` takes one short mutex (the session's input
ring), computes the level in O(n) without allocating in steady state, copies
into a bounded ring, wakes the ingest thread and returns (measured < 0.5 ms
with a 1.5 s decode in flight). A large chunk is processed in 100 ms slices;
between slices the push yields to any thread waiting for the input lock
(`std::mutex` is not fair, and `reset`/`cancel`/`close` wait for it while
holding the session mutex). `get_level` takes no lock: a seqlock with a
bounded retry over individually atomic fields (wait-free; a racing read is at
worst one publish stale). `finish`, `reset`, `cancel`, `set_context`, `close`
only flip state under the session mutex, which no thread holds across
inference. `flush` records a point in the input under the input lock alone:
the ingest thread reads up to it, ends the utterance there, and queues
FLUSHED once the FINALs sealed before the point are published. Only `poll`
with a timeout, `load_model`, and `engine_destroy` block.

**Lifetime.** Public handles wrap `std::shared_ptr`s; every session call
copies the pointer at entry, so the objects it touches outlive the call.
`close` must not run concurrently with any other call on the same handle (it
frees the handle). A host with a polling thread stops it with
`vocaret_session_wake` (sticky: every parked and every later `poll` returns
`CANCELLED` with `*out_event == NULL`, the notify hook fires once, nothing is
freed), joins the thread, then closes. `close` marks the session closed, also
wakes a poll that is already parked (best effort, not a contract), removes
the notify hook (waiting only for a hook
call already running, unless `close` runs inside that hook), requests abort of
its in-flight decodes and drops the handle; a worker may finish an aborted call
afterwards and frees the session then. Sessions outlive `engine_destroy`:
their calls return `SHUTDOWN`, except `poll`, which first delivers events that
were already queued and returns `SHUTDOWN` (immediately, even with
`WAIT_FOREVER`) once the queue is empty; `close` still works. A
`load_model_async` that races `engine_destroy` fails with `SHUTDOWN` (its
loader slot is reserved under the loader lock before its thread starts, so
destroy either joins it or it never starts). Events are single `malloc`
blocks, freeable from any thread at any time.

**Abort latency.** Abort is checked by whisper before every encoder pass,
after each encoder pass and after every decoder step; a decode waiting for a
pooled state also observes it. whisper.cpp does not pass the abort callback
into the ggml graph, so a running encoder pass finishes first: abort is
bounded by one encoder pass (~0.1-0.3 s for tiny/base with the elastic
context on 8 cores; ~1-3 s for turbo on CPU) or, during `load_model`, by the
warm-up decode. GPU backends do not honour abort in the middle of a graph
either. The model loader honours abort only between 4 MiB reads (it reads
tensors in 4 MiB pieces, and never before the first 4 MiB, which hold the
header and vocabulary), so aborting a load costs at most one 4 MiB read plus
whisper's walk over the remaining (zero-filled) tensors. This bounds `engine_destroy` and
the time until an aborted worker is free again; `close`, `cancel` and `reset`
themselves return immediately. Parakeet: the vendored runtime hands the abort
callback to the encoder graph (ggml checks it between nodes) and checks it
after every prediction/joint step, so an aborted decode ends within
milliseconds (`test_parakeet`: 13 ms from `cancel` to no decode job, in the
middle of a 2.9 s decode); its loader reads in 4 MiB pieces like the whisper
one.

**Memory.** Per session: the input ring is `max_buffered_audio_ms` at the
input rate; `push_audio` converts and meters in 100 ms slices through one
fixed conversion buffer (a huge push never allocates, and under DROP_OLDEST
only its newest ring-capacity samples are converted at all); phrase audio is
capped at `max_utterance_ms` (the live phrase, at most 4 queued segments, one
segment and one partial copy in flight); the event queue is capped at
`max_queued_events` (FINAL/terminal events are never dropped: when the queue
lacks room the session stops ingesting and decoding until the host polls;
an OVERRUN or ERROR replaces its undelivered predecessor, appended with a new
sequence number; at most one PARTIAL is undelivered). The count is capped,
not the bytes: every PARTIAL and FINAL carries the take's whole `transcript`,
so a queued event is as large as the take is long (about 1 KB per minute of
speech), and the memory budget counts 1 KiB per event. A host that keeps one
take open for hours should `reset()` between messages. Decode state is pooled:
one `whisper_context` per model (weights only, `*_no_state`) and
`max_parallel_decodes` `whisper_state`s per model; sessions own no backend
state.

Accounted memory = weights + pooled states + session buffers + vocabulary
caches. Weights and state sizes are taken from whisper's own buffer reports
during load (the kv-self cache is counted at the beam-search worst case, 7x),
e.g. base with one state: 337 MiB; Parakeet q8_0 with one state: 1026 MiB
(668.5 MB weights + per state 2.4 MB encoder output, 337.8 MB encoder and
67.1 MB decoder compute buffers, sized for the model's 50 s context). Sessions are estimated from their config
as an upper bound (float samples: 30 s @ 16 kHz input ring 1.9 MB + 7 x 24 s
phrase buffers 10.8 MB + events, ~12.3 MiB with defaults; Silero adds ~3 MiB;
typical use is far lower because phrases are short). Per model, the tokenised vocabulary tries are
cached by (terms, boost) and `preceding_text` tokens by text, each an LRU of
8 entries, and their bytes are added to the accounted total.
`memory_budget_bytes` is enforced at `load_model` (estimate before, exact
after) and `session_open`.

**Logging.** whisper/ggml logging is process-global, so one trampoline is
installed (once, before any whisper call) and dispatches to the engine sink
bound to the calling thread. Library threads bind their engine; `load_model`
binds the caller's thread for its duration (so load logs reach `log_fn` on
that thread). Lines from threads with no binding (ggml's transient compute
threads) are dropped. With no `log_fn` nothing is printed, ever. Whisper's
"failed to encode" after an abort is demoted to DEBUG; the streaming VAD's
per-call INFO lines too. `log_fn` may be called from several threads at once
and no library lock (engine, session, scheduler) is held while it runs: lines
produced under a lock are formatted into a buffer and logged after the unlock,
and the sink itself is lock-free (an in-flight counter lets `engine_destroy`
wait for running callbacks). A slow callback therefore slows only the thread
that logs (measured in `test_pass2`: a 150 ms callback leaves `get_stats`, `unload_model` and
`close` under 1 ms).

## Behaviour

**Ingest.** Input is resampled to 16 kHz (Kaiser-windowed sinc, 16 zero
crossings, cutoff 0.92 x the lower Nyquist, ~-85 dB stopband; passthrough at
16 kHz; exact timeline), VAD-scored, and fed to the endpointer:
speech onset after `min_speech_ms` -> SPEECH_START with `pre_roll_ms` of audio
before the onset; trailing silence >= `endpoint_silence_ms` (Silero-style
hysteresis, `threshold - 0.15`) -> SPEECH_END + final. Inside an utterance a
pause of `commit_pause_ms` after `commit_min_speech_ms` of speech commits the
phrase before it (see "Phrase commits"); when the phrase being decoded reaches
`max_utterance_ms` it is committed at the quietest 20 ms in its last 3 s and
the utterance continues (one FINAL). `VAD_OFF`: one utterance from the first
audio to `finish()` (phrases still cut at the cap). A DROP_OLDEST gap ends an
open utterance (enough silence is fed to trigger the endpoint) and the
timeline jumps by the rest.

Onset back-dating: a VAD confirms speech late - Silero by ~0.5 s at the start
of a stream, where its recurrent state has no context, so with
`onset - pre_roll_ms` the first word(s) of push-to-talk dictation were cut
(fleurs-en-01769 started at 464 ms with "the Egyptians", losing "Built by").
For Silero's first utterance of a stream (or generation), and for an onset
within 1 s of the last reset of its state (the end of the previous
utterance), the onset is back-dated through the contiguous audio that stays
>= 6 dB above the quietest 20 ms of the recent audio (the local noise floor)
and within 30 dB of the confirmed speech's level (a click or breath far below
the speech does not count), at most 1 s, never before the previous utterance's end; the utterance then
starts 100 ms before that point if that is earlier than `onset - pre_roll_ms`,
otherwise the start is left alone. A first utterance whose back-dated onset
lies within 300 ms of the stream start starts at the stream start (there may
be no quiet audio yet to measure a floor in). Leading room tone stays out
(it is not 6 dB above itself). A warm Silero and the energy VAD keep their
onset: moving window starts that need no change only reshuffled whisper's
output on unrelated clips, both ways (a 1 s-wide "everything since the stream
start" rule made small invent a 9-word tail on fleurs-de-01820).

**Energy VAD.** 20 ms frames, 120 Hz-4 kHz band energy vs an adaptive floor
(starts at -70 dBFS, falls fast, rises slowly; quiet noise-like room tone in
the first 200 ms is adopted directly; > 3 s of continuous high-SNR
noise-like frames is absorbed quickly). Spectral flatness marks frames as
voiced. A tone or a noise burst counts as speech; digital silence does not.
Frames under an absolute gate are never confident speech: -62 dBFS until the
session has had clear voiced speech, then 38 dB under the loudest recent
voiced frame (decaying 0.5 dB/s), clamped to -78..-50 dBFS. A fixed
-62 dBFS gate was tried first; it which dropped whole FLEURS clips recorded at -60 dBFS
(base, FLEURS en, language pinned: WER 21.1% -> 11.8%; de 22.7% -> 23.2%,
one tail-noise hallucination).
**Silero** (built in, or the file given as `vad_model_path`): one `whisper_vad_context` per session, created
on the ingest thread, fed in 512-sample windows with `detect_speech_no_reset`,
state reset per utterance. Silero hears speech by its shape but stops seeing
it when the whole signal is very quiet (loud samples below about -60 dBFS),
where Parakeet still transcribes it. So Silero gets a copy of the input
raised by up to 24 dB (`VadGain` in `vad.cpp`): the loudest recent sample is
aimed at -20 dBFS, a window's own peak counts before its gain is chosen (a
loud word or a click is never raised, nothing clips), and after loud input
the gain comes back at 3 dB a second. The audio that is decoded is not
changed. Measurements: [MEASUREMENTS.md](MEASUREMENTS.md).

**Decode scheduling.** Work items per session: a FIFO of *segments* (phrase
commits and the utterance's final, at most 4 queued; a commit that has not
started absorbs the next contiguous segment of the same utterance, so a
backlog becomes one longer decode instead of several, still in order; a
commit becomes schedulable once its 1 s of right seam context has arrived)
and a "partial wanted" flag for the live phrase. Per session at most one segment and
one partial are in flight (on different workers when `max_parallel_decodes >
1`); segments of a session complete strictly in order and none is ever
skipped. Workers scan the run queue round-robin and take segments before
partials; a partial snapshot is taken when a worker starts it, so it always
covers the newest audio (latest-wins; superseded requests count as
`partial_decodes_skipped`); a partial never starts sooner than
`max(partial_interval_ms, ema(partial decode time) / 0.7)` after the previous
one; when a segment is queued and every worker is busy, the most recently
started partial is aborted. Results for an old generation/epoch are dropped.
When the event queue lacks room for a segment's events (FINAL + ERROR +
FINISHED, or one event for a commit) the segment waits; the ingest thread
stops queuing segments when 4 are queued (input then backs up into the input
ring and the overrun policy applies).

**Streaming on a non-streaming model.**
1. The utterance is a sequence of phrases. The live phrase (audio since the
   last cut, <= `max_utterance_ms`) is what partials decode; earlier phrases
   are committed text or waiting for their commit decode.
2. Elastic audio context: `audio_ctx = ceil(window / 20 ms) + 64`, rounded up
   to 32, floor 256 (5.12 s), full context when that reaches 1500. See
   "Measurements".
3. Agreement-gated partials: the longest common (case/punctuation-insensitive)
   prefix of consecutive hypotheses becomes stable, never the last word of the
   newest hypothesis and only words ending >= 1 s before the window end. Stable
   text never retracts within an utterance; a disagreeing hypothesis is aligned
   to the stable words (semi-global word edit distance) and contributes only its
   tail; a hypothesis that disagrees with most stable words is ignored.
   In multi-language sessions nothing settles before the language is decided.
   With a separate partial model nothing settles by agreement (see
   "Two-model sessions").
4. PARTIAL text = committed phrases + provisional text of phrases waiting for
   their commit decode + the live phrase. `stable_bytes` covers committed text,
   then the promised (stable) words of waiting phrases, then the live phrase's
   stable words, as long as everything before them is settled.
5. FINAL = committed phrases + a final decode of the last phrase with the
   quality preset. Stable words are promises: a commit keeps the promised words
   of its phrase verbatim and takes only the rest from the commit decode
   (aligned after them; if the alignment is unreliable, by word time). The
   final decode of the last phrase is authoritative for that phrase, so it may
   still correct stable words of the last phrase (`stable_bytes` is a promise
   about later PARTIALs).
6. Token timestamps (whisper's post-processing) are always on; they give word
   times to stabilisation, cuts and word details. Word details span all
   phrases (utterance-relative times shifted to the session clock).

**Phrase commits** (`commit_pause_ms`, `commit_min_speech_ms`). Without them
the final decode covers the whole utterance, so the time from the endpoint to
the FINAL grows with the utterance (and with the model: a 10 s window costs
turbo several seconds on CPU). With them, a pause of at least
`commit_pause_ms` (default 300, below `endpoint_silence_ms`) after at least
`commit_min_speech_ms` of speech in the current phrase (default 2000) cuts the
phrase in the middle of the pause and queues it as a COMMIT for the final
model, at final quality, in the background while the user keeps speaking. Its
text becomes settled (PARTIALs show it at once) and the decoder prompt for
what follows; at the endpoint only the last phrase is decoded. Commits run in
order, are never dropped (a failed commit keeps its provisional partial text
and reports an ERROR event), and do not end the utterance: still one
SPEECH_END and one FINAL. The `max_utterance_ms` cut is a commit too, with or
without pause commits. Pause commits are opt-in: `commit_pause_ms` 0 (the
default) and `VOCARET_COMMIT_OFF` both mean off; an explicit 100 ..
`endpoint_silence_ms` - 1 enables them for any model. They shorten the time
to the FINAL of long utterances on large models, but on full FLEURS sets
(40 clips each, language pinned, as fast as possible, Silero, 4 threads) they
cost far more accuracy than the small realtime sample below suggested:

| model | setting | WER en | WER de |
|---|---|---|---|
| large-v3-turbo-q8_0 | no pause commits | 7.8% | 5.6% |
| large-v3-turbo-q8_0 | commits 300 ms, seam context 1000 ms (the earlier default) | 9.9% | 8.2% |
| large-v3-turbo-q8_0 | commits 300 ms, `VOCARET_SEAM_CONTEXT_MS=0` | 8.3% | 7.3% |
| medium-q5_0 | no pause commits | 6.8% | 6.8% |
| medium-q5_0 | commits 300 ms, seam context 1000 ms | 7.1% | 8.2% |

Typical damage: words repeated or garbled across a seam ("...such as Goethe,
Ficht, Fischt and Schlägel, Fischt and Schlägel", "But later said that he
would return to Texas but later said that he would remain...").

Seams. A phrase decoded on its own loses the acoustic context on both sides
of the cut, and whisper garbles words next to a window edge. A commit
therefore waits for 1 s of audio after the cut (or the endpoint, or a forced
cut, whichever comes first) and decodes the phrase plus that right context.
Of its words it keeps those that start before the cut (the next phrase's
audio starts there, so an earlier word can only come from this decode, and
the last word before a pause often stretches into it), minus any word in a
whisper segment that starts within 700 ms after the cut (segment times are
predicted timestamp tokens, more reliable than whisper.cpp's token-level
word times, which sometimes put the first words after the pause before the
cut). The next phrase starts at the cut, with the committed text as its
prompt. If it begins with up to 8 words that repeat the end of the committed
text (same words up to an inflected ending, a quarter of them may differ in
runs of 4+, first and last must match; within the seam context in time),
they are dropped as a seam duplicate. A commit/final with more words than
2 + 6 per second of max(VAD speech, half the phrase) is rejected by the
guard: that is whisper continuing its prompt over a near-silent tail (only
for backends with a prompt; on Parakeet it rejected real fast speech). Left
(before-the-cut) audio context was tried and rejected: prompted with text
that the overlap audio repeats, whisper places the overlap words wrongly and
the time filter then drops real words. Measured with base, no partials,
FLEURS de / en (40 + 40 clips, one seam per utterance in this
as-fast-as-possible mode, before the VAD gate change), WER change against
one-shot decoding: no seam context +2.1 / +2.2 points, 1 s on both sides
+5.4 / +4.8, 1 s right context +1.4 / +0.9. Realtime with turbo, the
remaining seam errors were duplicated words ("2005 campaign campaign", "und
mit primitivem und mit primitiven", a repeated 7-word clause with base) and
one prompt continuation over a near-silent tail; the segment split, the
fuzzy multi-word de-duplication and the words-per-second guard remove those
(small + turbo, English realtime set: 21.2% -> 6.9%, one-shot 5.8%).

**Two-model sessions** (`partial_model_id`). PARTIAL decodes run on the
partial ("draft") model, every commit and FINAL on `model_id`. Both models
are checked against the language allow-list at open and referenced by the
session (unloading either -> `MODEL_IN_USE`); each model keeps its own pool of
`max_parallel_decodes` states, and a job only ever holds one state. Because
draft and final model disagree on wording, agreement between partials does
not settle text in this mode (it would be a promise the final model breaks);
only committed text settles, so the stable prefix advances phrase by phrase.
The language pre-pass (below) uses the partial model when it is
multilingual.

**Quality.** FAST: greedy, no fallback. BALANCED (default): greedy; a final
is re-decoded once with beam 5 when mean token probability < 0.55, the
repetition guard tripped or avg log-prob < -1; the better avg log-prob wins.
ACCURATE: beam 5 finals with whisper's temperature fallback. Partials are
always greedy.

**Languages.** One code pins it. Several: the language is decided once per
utterance, by the first decode with >= 1.2 s of speech (a partial) or the
first commit/final, and reused by every later decode of that utterance.
1. Pre-pass: before that first decode, an encoder-only pass over the first
   <= 3 s with a small `audio_ctx` (slice / 20 ms + 10, rounded up to 16;
   at least 256 for models with >= 24 encoder layers, where 160 doubled the
   error rate) scores the allow-list: `whisper_full_with_state` is stopped by
   its abort callback right after the encoder, then one decoder step on
   `<|startoftranscript|>` reads the language logits. Runs on the partial
   model when it is multilingual (cheapest model at hand). The decode then
   runs in the language this estimate (with hysteresis, below) picks. The
   pre-pass is skipped when it would cost about as much as the decode itself:
   same model and the window's encoder context (floor 256) < 2x the
   pre-pass context: windows of ~1.9-4.5 s on tiny..small, < ~8.3 s on
   large models; then the decode runs in the prior and step 2 decides.
2. Second opinion for free: the decode itself leaves its encoder output in
   the state, and one more decoder step on `<|startoftranscript|>` scores the
   languages on the whole window (`whisper_lang_auto_detect_with_state` and
   `whisper_full`'s auto-detect would both re-encode). Only used when whisper
   encoded the window exactly once: if its decoder stopped early and it
   re-encoded the rest, the state holds the tail (often silence, which reads
   as English) and the estimate is discarded.
3. Decision: probabilities renormalised over the allow-list, the two
   estimates pooled log-linearly, each weighted by the audio it saw (pre-pass
   slice vs window), so a short confident slice cannot outvote the whole
   window; the previous utterance's language (first: `initial_language`) is
   kept unless the alternative wins by 0.30 (0.45 with < 2 s of speech). Only
   if this decision differs from the language the decode used is the window
   decoded again.
4. BALANCED/ACCURATE commits/finals with mean token probability < 0.55 and a
   close call (< 0.25 apart) are also decoded in the runner-up; better avg
   log-prob wins.
5. A commit/final with >= 1 s of voiced speech (Silero: of VAD speech) that
   comes out empty or guard-rejected is decoded once more in the runner-up
   (or the other allowed) language; an empty result after that is logged at
   INFO with the reason (`decoder produced no text`, `guard: ...`), and so is
   every empty FINAL with that much speech.
English-only model + any non-`en` code -> `UNSUPPORTED` at open.
Parakeet has none of this (no language ID); see "Backends".

**Context biasing.** (a) Prompt (<= 200 tokens): vocabulary glossary
(`" A, B, C."`, <= 64 tokens), then the tail of `preceding_text`, then the
utterance's committed text (<= 120 tokens, always kept). The tokenised
glossary + trie are cached per model by (terms, boost) and the
`preceding_text` tokens by text (LRU of 8 each, counted in accounted memory),
so a host calling `set_context` per keystroke re-tokenises only the
preceding text. (b) Trie boost through
`logits_filter_callback`: each term is tokenised in 6 surface forms (as given,
lower-case, capitalised; each with and without a leading space) into a token
trie. Each step, every suffix of the decoded tokens that is a trie path
boosts its continuations by `vocabulary_boost` (default 2.0) and term starts
by 0.35 x that. Stateless (safe for beam search's parallel callbacks).
`vocabulary_boost < 0` = prompt only. Measured on the demo samples (base):
"Readies" -> "Redis", "Qubekla" -> "kubectl" (prompt), tiny "use state" ->
"useState" (needs the trie). Words matching a term get
`VOCARET_WORD_FLAG_VOCABULARY`.

**Hallucination guard** (`suppress_hallucinations`, default on):
windows the VAD did not call speech are never decoded (finals with < 80 ms of
speech, and with the energy VAD windows with < 120 ms of *voiced* speech, are
rejected without decoding: Whisper writes fluent sentences on white noise);
results with no-speech prob > 0.6 and avg log-prob < -1 are rejected; n-gram
loops are cut after the first copy (1-gram x5, 2-gram x4, 3..7-gram x3, any
8+-word run repeated verbatim); a trailing echo is dropped: the last >= 4
words repeat an earlier run of the same hypothesis (same first word, at most
a quarter of the others different) and are packed tighter than 8 words/s by
their timestamps (turbo with the reduced encoder
context sometimes re-reads the start of the window into its trailing
silence: fleurs-en-01812 ended "...existing infection. One experimental
vaccine appears to help to reduce Ebola." with those 9 words in 0.7 s; full
context avoided it at 2.6x the time, a larger margin did not; a genuine
spoken repeat has normal timings and stays); likewise a trailing run of >= 3
words that each have p < 0.5 and are packed tighter than 8 words/s is
dropped (text invented after the speech ended: "... zu müssen. und dann
kommt es wieder in die nächste Minute." with the last 9 words in 0.32 s); a
result consisting only of known
hallucination lines (`src/hallucinations.cpp`, one table, English + German) is
dropped. Lines are tiered: subtitle/channel boilerplate ("Untertitel der
Amara.org-Community", "Thanks for watching!") always; plausible dictation
("Thank you.", "Danke.") only with weak evidence (< 400 ms of speech, mean
token p < 0.6 or no-speech > 0.3). With phrase commits all of this applies
per phrase (gating by the phrase's own speech, rejection, loops, line table on
the phrase's words), and the boilerplate tier once more to the whole
utterance. A rejected utterance still emits a FINAL with empty text (with an
INFO log line when it had >= 1 s of speech).

**Word details** (`word_details`): FINAL events carry words with start/end ms
on the session clock and confidence = mean token probability;
`VOCARET_WORD_FLAG_UNCERTAIN` below 0.45. Text never contains U+FFFD: when
whisper emits a broken multi-byte sequence (or a literal replacement
character; turbo f16 on fleurs-en-01660 wrote "Schl�gel") the bad bytes
are dropped from the word and the word is flagged
`VOCARET_WORD_FLAG_UNCERTAIN`.

**Events.** Text never has leading/trailing whitespace; `sequence` is strictly
increasing per session (a replaced PARTIAL is removed and the new one appended
with a new number, so numbers can skip); `generation` starts at 0,
`utterance_id` at 1. `latency_ms` (FINAL) = endpoint detected (or finish()) to
event queued.

## Configuration reference

Always initialise structs with `*_init`, which writes these defaults; for
most fields 0 also means the library default, but for `partials`,
`suppress_hallucinations`, `quality` (session) and `gpu`, `log_level`
(engine) 0 is a real value: no partials, guard off, FAST, GPU off, logging
off.

| engine | init | 0 means / range |
|---|---|---|
| `num_threads` | 0 | physical cores, 1..8; <= 64. Scales with cores; under contention a decode slows in proportion (ggml barrier patch, see `native/patches/ggml`) |
| `max_parallel_decodes` | 0 | 1; <= 8 |
| `max_sessions` | 0 | 16; <= 4096 |
| `memory_budget_bytes` | 0 | unlimited |
| `gpu` | `VOCARET_GPU_AUTO` | uses a GPU backend only if one is compiled in |
| `gpu_device` | 0 | |
| `vad_model_path` | NULL | the built-in Silero v6.2.0 (`assets/`, MIT, compiled in; 885 KB counted in accounted memory); builds without whisper.cpp: energy VAD only |
| `log_fn` / `log_level` | NULL / `WARN` | |

| session | init | 0 means / range |
|---|---|---|
| `input_sample_rate` | 0 | 16000; 8000..192000 |
| `model_id` | NULL | required |
| `languages` | NULL | `"en"`; whisper codes, comma-separated |
| `initial_language` | NULL | first of `languages`; must be in the list |
| `partials` | 1 | 0 = finals only |
| `partial_interval_ms` | 0 | 300; 50..10000 |
| `endpoint_silence_ms` | 0 | 650; 100..10000 |
| `endpoint_open_silence_ms` | 0 | 1000 (at least `endpoint_silence_ms`): endpoint while the latest decode does not end a sentence; `VOCARET_ENDPOINT_OPEN_OFF` = always `endpoint_silence_ms`; ..10000 |
| `min_speech_ms` | 0 | 160; 20..5000 |
| `pre_roll_ms` | 0 | 240; ..2000 |
| `max_utterance_ms` | 0 | 24000; 2000..28000. Longest phrase decoded at once (reaching it commits) |
| `vad_mode` | `AUTO` | Silero (built in or `vad_model_path`); FakeBackend sessions use the energy VAD unless `vad_model_path` is set (their tests use tones); `SILERO` in a build without whisper.cpp -> `UNSUPPORTED` |
| `vad_threshold` | 0 | 0.5; (0, 1) |
| `quality` | `BALANCED` | |
| `word_details` | 0 | |
| `suppress_hallucinations` | 1 | |
| `max_buffered_audio_ms` | 0 | 30000; 100..600000 |
| `overrun_policy` | `REJECT` | REJECT is all-or-nothing per chunk |
| `max_queued_events` | 0 | 64; 8..65536 |
| `context.vocabulary_count` | 0 | <= 1000 terms, each <= 256 bytes after trimming |
| `context.preceding_text` | NULL | last 2 KiB kept |
| `context.vocabulary_boost` | 0 | 2.0; < 0 = prompt only (Parakeet: correction only); <= 20 |
| `partial_model_id` | NULL | NULL/"" = `model_id`; must be loaded and support `languages` |
| `commit_pause_ms` | 0 | no pause commits (`VOCARET_COMMIT_OFF` is the same); explicit 100..`endpoint_silence_ms`-1 enables them (300 is a good start) |
| `commit_min_speech_ms` | 0 | 2000; 500..20000 |
| `cleanup` | 0 | FILLERS, REPEATS, HYGIENE; `VOCARET_CLEANUP_OFF` = none; unknown bits -> `INVALID_CONFIG` |

Struct versioning: ABI version 1 (`VOCARET_ABI_VERSION`) is the first
released layout; hosts compare `vocaret_abi_version()` with the macro at
startup. Public structs have no implicit padding (`static_assert`s in
`c_api.cpp` check every size and the end of every last field) and only ever
grow at the end; each release that appends fields adds its size to the
library's table of released sizes. A struct's `struct_size` must be a released
size (today exactly `sizeof` in this header) or larger than the newest one (a
newer caller: unknown fields are ignored); anything else, including 0 and
sizes that end inside a field, is `INVALID_ARGUMENT` naming the struct. The
`vocaret_*_init` functions are inline wrappers around exported
`vocaret_*_init_sized(ptr, sizeof(*ptr))`, which write at most that many
bytes, so an older caller's smaller struct is never overrun. Out-structs
(`vocaret_model_info`, `vocaret_level`, `vocaret_engine_stats`) follow the
same size rule (set `struct_size = sizeof`); the library writes its own size.
A nested `context` with `struct_size 0` is empty.

## FakeBackend

Selected by model paths starting with `fake:`; always compiled in, loads
instantly, reads no file, runs the full session/scheduler machinery.

```
fake:[key=value:]...[script words]
  delay=<ms>        simulated decode time, slept in 2 ms slices, abortable (default 0)
  ms_per_word=<ms>  audio per script word (default 250)
  conf=<0..1>       token probability (default 0.9)
  lang=<code>       language reported by detection (default en)
  langp=<0..1>      its probability (default 0.95)
  multilingual=0|1  0 = behaves as an English-only model (default 1)
  fail=<n>          every n-th backend call fails (default 0). With fail=1 every
                    decode fails: a FINAL becomes an ERROR event plus an empty
                    FINAL (join VOCARET_JOIN_NONE). With n >= 2 the engine's
                    retries usually absorb the failure and no ERROR appears;
                    use fail=1 to provoke one
  only_lang=<code>  decodes in any other language return no text (tests the
                    runner-up retry for voiced-but-empty results)
  transducer=0|1    1 = capabilities of a transducer (Parakeet): no language
                    selection/detection, no prompt, no beam, audio context from
                    the previous utterance; the language is estimated from the
                    script text (default 0)
  period=0|1        1 = every decoded window ends with a full stop, as Parakeet
                    tends to write (default 0)
```

The script defaults to `the quick brown fox jumps over the lazy dog`. A decode
of window `[offset, offset+N)` ms of an utterance returns script words
`ceil(offset/250) .. ceil((offset+N)/250)-1` (cycling), i.e. word `i` belongs
to the window that contains its start `i*250`, so consecutive phrases split
the script exactly (no word lost or repeated at a cut); from the utterance
start a window returns the first `ceil(N/250)` words; word timestamps are
`i*250 .. i*250+200`; a word ending in `.`/`!`/`?` closes a segment. The
language pre-pass reports `lang`/`langp` like the decode-time detection. Unknown
`key=` options are an error (`MODEL_INVALID`); the first token that is not
`key=value` starts the script, e.g. `fake:delay=40:hello world`.
Note that a script shorter than the utterance repeats, and the repetition
guard cuts verbatim repeats of 8+ words (use a longer script or
`suppress_hallucinations = 0` if a test needs long cycling output).

## vocaret-cli

```
vocaret-cli info
vocaret-cli transcribe --model <path|fake:...> [options] file.wav...
  --partial-model <path>   --vad-model <path>   --lang en,de   --initial-lang <code>
  --threads N   --parallel N   --chunk-ms 100   --realtime | --speed X
  --quality fast|balanced|accurate   --vad auto|energy|silero|off   --vad-threshold p
  --endpoint-ms ms   --max-utterance-ms ms   --partial-interval ms
  --commit-pause ms   --commit-min-speech ms   --no-commits
  --vocab a,b,c | --vocab-file f   --boost x   --context "text"
  --no-partials   --words   --no-guard   --warmup   --json   --log-level off|error|warn|info|debug
vocaret-cli stream --model <path|fake:...> [the same options] [--rate 16000]
vocaret-cli langid --model <path> [--lang en,de] [--slice-ms 3000] [--ctx N] [--threads N] file.wav...
vocaret-cli cleanup [--lang en] [--cleanup <list>] [file.txt...]
```

`stream` holds one live session for a host process: framed audio and
control on stdin, JSON lines on stdout (`{"type":"ready"}`, every event, the
level about 30 times a second, and `{"type":"rejected"}` for a command the
session refused, so a host waiting for FLUSHED or FINISHED knows it will not
come). It exits with 0 after a quit frame or the end of stdin, and with 2
when a frame was not valid. The frame format is in the comment above
`cmd_stream` in `tools/vocaret-cli/main.cpp`; `packages/node` wraps it.

`--partial-model` loads a second model for PARTIALs (two-model session);
`--model` decodes commits and finals. `langid` (diagnostic) runs the
encoder-only language pre-pass on the first `--slice-ms` (default 3000) of
each 16 kHz file with `audio_ctx` = `--ctx` encoder positions (default 0 =
full 1500; sessions use slice / 20 ms + 10, rounded up to 16) and prints one
JSON line per file (decided language, its probability, ms).

`cleanup` (diagnostic) runs the cleanup stage on text instead of audio: one
utterance per line, from the files or from stdin, written as a recogniser
would write it. For each it prints a JSON line with the cleaned `text` and the
voice `command` it would report (0 = none; with `command_target`,
`command_replacement` and `command_said` when there is one). No model is
loaded. Every word counts as 300 ms long, 50 ms from the next, with confidence
0.9; `<gap>` between two words adds a 300 ms pause. `bench/run_commands.py`
uses it to count dictation taken for a command. Like `langid` it is not in the
CLI built against the dispatch loader.

Reads 16/24/32-bit PCM and 32-bit float WAV at any rate (channels averaged)
and pushes at the file's rate (the library resamples). Default pacing is as
fast as possible with correct backpressure (on `OVERRUN` it polls and retries;
no audio is lost); `--realtime` paces at 1x wall clock. With `--json` stdout
carries only JSON lines (logs go to stderr):

```
{"type":"event","file":..,"kind":"speech_start|partial|speech_end|final|finished|cancelled|overrun|error",
 "seq":..,"generation":..,"utterance":..,"t_ms":<wall ms since the file started>,"text":..,"stable_bytes":..,
 "language":..,"language_confidence":..,"confidence":..,"audio_start_ms":..,"audio_end_ms":..,
 "decode_ms":..,"latency_ms":..,"dropped_ms":..[,"status":..,"message":..][,"words":[{"text","start_ms","end_ms","confidence","flags"}]]}
{"type":"summary","file":..,"text":<finals joined with a space>,"languages":[..],"audio_ms":..,"wall_ms":..,
 "push_ms":..,"decode_ms_total":..,"rtf":<decode_ms_total/audio_ms>,"first_partial_ms":<wall ms to first PARTIAL, -1 if none>,
 "final_latency_ms":{"max":..,"mean":..},"n_partials":..,"n_utterances":..,"n_errors":..,"model_load_ms":..,
 "decodes":..,"partials_skipped":..,"speed":<0 = as fast as possible>}
```

`decode_ms_total` counts every backend call for the file (partials too), from
the engine's stats. The summary also carries `"backend"` (`whisper`,
`parakeet`, `fake`) and `"model_type"`; without `--json` the model line on
stderr names the backend. `info` prints `vocaret_build_info()`, one
`backend ...;` entry per compiled-in backend. The CLI waits at most 60 s for
FINISHED per file.

## Fuzzer

`tests/test_fuzz.cpp` feeds generated input to the parts of the library that
take text or configuration from outside and checks invariants that must hold
for any input. It is seeded and deterministic, needs no model, and runs with
the other tests (a few seconds):

| target | input | checked |
|---|---|---|
| `text` | arbitrary bytes and valid UTF-8 from many scripts | no out-of-bounds read; normalising is idempotent; split and join round-trip; joining a prefix gives a byte prefix |
| `cleanup` | token streams of cue words, fillers, symbol words, commands, numbers, punctuation, in English and German, with every rule mask | every word comes back exactly once (kept, or flagged removed); output is valid UTF-8; no rule enabled means no change; same input, same output |
| `vocabulary` | odd terms (`C++`, `.NET`, empty, 400 bytes) against random words | valid UTF-8, no empty words |
| `stabiliser` | sequences of mutated partial hypotheses | settled words are never retracted; the settled byte count is a valid boundary |
| `guards` | hallucination guard, loop cutting, language guess | never grows the text; confidence in range |
| `resampler` | any rate from 8 to 192 kHz, any chunking, denormals | exact output count, finite and bounded samples |
| `structs` | every `*_init_sized` and every size-checked call with sizes from 0 to twice the struct | nothing written past `struct_size`; only released sizes accepted |
| `sessions` | random session configurations and call sequences on the FakeBackend, hostile strings and samples | every call returns a known status; `finish()` leads to `FINISHED`; nothing leaks (debug counters) |

```sh
VOCARET_FUZZ_ITERS=200000 VOCARET_FUZZ_SEED=7 tests/test_fuzz     # search longer, another seed
VOCARET_FUZZ_ONLY=cleanup tests/test_fuzz                          # one target
```

A failure prints the target, the iteration, the seed and the input, so it can
be replayed. CI runs it again under ASan and UBSan with a seed that changes
every run. It found an out-of-bounds read in the language guess (an empty
language list) on its first run.

## Tests

`ctest` runs (labels `fake`, `whisper`): `test_api` (validation, struct_size,
init defaults, errors, model registry, async load), `test_dsp` (resampler,
VAD, level, text, stabiliser, guard incl. trailing echo vs a spoken repeat), `test_lifecycle` (flows, reset in every
state, cancel mid-decode, close < 50 ms during a 2 s decode, destroy with live
sessions, events after destroy), `test_backpressure` (push wall time under
load, flood without polling under REJECT and DROP_OLDEST (the session
continues whenever the queue is drained), all-or-nothing,
utterance cap = commits, one FINAL with every word once), `test_flush`
("final now": FINAL without the endpoint wait, FLUSHED after it and also
with nothing in progress, back-to-back takes never merged, VAD off, flush
then finish, the limit of 16 pending, reset discards, ten takes unpolled
within the event cap), `test_partials`
(stable prefix monotonic, sequence, one undelivered partial, coalescing, a
long utterance with commits, languages), `test_notify` (edge trigger,
immediate call, never after `set_notify(NULL)`/`close`, once on destroy),
`test_stress` (8 threads x every call on 4 shared sessions + session and model
churn + hook swapping, live-object counters must return to 0;
`VOCARET_STRESS_SECONDS`, default 4), `test_cleanup` (153 table cases of the
cleanup stage in English and German, event-level verbatim text and removed
words), `test_pass2` (two-model routing,
refcounts and `MODEL_IN_USE` for both models, unsupported partial model;
phrase commits with one and two models: commits ordered, FINAL = every word
once across seams, one FINAL, partials between commits; no byte of
`transcript` reported stable ever changes later, PARTIAL `stable_bytes` on UTF-8 boundaries after cleanup,
`vocaret_session_wake` (parked poll, later polls, queued events, twice,
after finish, hook once), `VOCARET_JOIN_NONE` on an empty FINAL, the level
decaying to silence without audio and cleared on finish, zero-length push
after finish/cancel, init_sized never writing past the size given, rejected
struct sizes; word details across
phrases; every input struct at its v1 size and one byte less; close while
another thread is parked in poll; close and `set_notify(NULL)` from inside the
hook, also from the destroy-triggered call; coalesced ERROR/OVERRUN ordering;
a 600 s push under both policies and a reset racing a 300 s push;
`load_model_async` vs destroy; reset after a DROP_OLDEST gap; a 150 ms log
callback vs get_stats/unload/close; runner-up retry for voiced-but-empty
results; injected allocation failures while publishing a FINAL, building a
job and in an ingest round; pause commits off with 0 and COMMIT_OFF; no
U+FFFD in event or word text), `test_whisper` (real models;
exit 77 = skipped when `models/ggml-{tiny,base}.bin` are missing; includes the
tiny + Silero + `en,de` regression on `bench/data/de/fleurs-de-01677.wav`,
base + Silero keeping the first word of fleurs-en-01769/01936 at the stream
start, and commits vs one-shot on jfk.wav), `test_parakeet` (label
`parakeet`; exit 77 when `models/ggml-parakeet-tdt-0.6b-v3-{q8_0,q4_k}.bin`
is missing: model info/capabilities, a truncated model file ->
`MODEL_INVALID` with nothing left accounted, language validation, jfk batch
and realtime, first words of fleurs-en-01769/01936 with Silero, 1.5x fast
speech kept whole,
fleurs-de-01677 with `en,de` -> German text and label, switch-00 (English
then German) -> one label per utterance and both sentences present, two
mixed clips with vocabulary (terms found and flagged, fewer without), cancel
in the middle of a decode, two sessions decoding at once, the vocabulary search
against greedy on audio with no term spoken: same words, word times within
80 ms). Debug
live-object counters live in `src/debug.h` (not part of the ABI).

## Diagnostics

Environment variables read by the whisper backend (tuning/measurement only,
not API): `VOCARET_ELASTIC_CTX=0` disables the elastic audio context,
`VOCARET_ELASTIC_MIN=<n>` / `VOCARET_ELASTIC_MARGIN=<n>` override the floor
and margin (encoder positions of 20 ms). `src/debug.h` has the equivalent
`vocaret_debug_set_elastic()`. `VOCARET_SEAM_CONTEXT_MS` (default 1000) and
`VOCARET_SEAM_LEFT_MS` (default 0) override the commit seam context,
`VOCARET_VOCAB_START_RATIO` the term-start boost ratio (both backends).
Parakeet: `VOCARET_PARAKEET_DECODE_THREADS=<n>` sets the threads of the
per-token graphs (0 = `num_threads`; default `min(num_threads, 2)`),
`VOCARET_VOCAB_FIX=0` turns the post-hoc vocabulary correction off,
`VOCARET_CONTEXT_MS=<ms>` sets the utterance context carried into the next
decode (default 3000, 0 = off), `VOCARET_SPEC_FINAL=0` turns speculative
finals off. `VOCARET_VAD_GAIN=0` feeds Silero the input as it is (no level
raise for quiet input). The debug decode line also says how many words the loop / echo /
crammed-tail cutters removed and why a result was rejected. `src/debug.h` also
has `vocaret_debug_inject_fault()` (allocation-failure injection for tests)
and `vocaret_debug_detect_language()` (the pre-pass alone, used by
`vocaret-cli langid`). `--log-level debug` logs one line per decode
(window, language, mean p, avg log-prob, no-speech, audio_ctx, passes, ms).

`VOCARET_TIMINGS=1` prints, for every Parakeet decode, where the time went
(stderr): mel, encoder, joint network, predictor (graph build, allocation,
compute) and token selection. `VOCARET_PARAKEET_THREADPOOL=0` restores
ggml's per-graph worker threads, `VOCARET_PARAKEET_POLL=<0..100>` makes idle
pool workers spin before they sleep (0, the default, is the measured best:
spinning workers slowed decodes down as soon as other work competed for the
cores), `VOCARET_VOCAB_DEPTH_SCALE=<x>` scales the vocabulary boost with
how much of a term is already matched (0 = flat, the default). Measured on
the 36 developer sentences with scales 0.5 to 4: between 72 and 74 of 83
terms and 9.3% to 10.3% word errors against 72 and 10.1% flat, in no order,
and no change on 80 FLEURS clips given the same terms as unrelated
vocabulary (5.5%). That is within the noise of a set this small, so the
default stays flat.

**Where a Parakeet decode spends its time** (i7-9700K, recommended model,
a 6.7 s utterance, 4 threads): the encoder about 75%, the per-token loop
about 25%: two small graphs per emitted token, 2.2 ms per token together
(2.65 ms before the persistent thread pool; building and allocating those
graphs is under 0.05 ms, the rest is arithmetic on quantised weights), mel
features 1%. More decode threads do not help the token loop.

## Measurements

Accuracy, speed, latency and memory, with the method for each number, are in
[MEASUREMENTS.md](MEASUREMENTS.md). The short version for the recommended
model is in [models/README.md](../models/README.md).

## Known limitations

- Abort latency is up to one encoder pass for whisper (whisper does not hand
  the abort callback to ggml); Parakeet stops between graph nodes.
- Parakeet: no language identification from audio; the reported language is
  a text estimate with function-word lists for en, de, fr, es, it, nl only
  (other allowed languages keep the previous label). One utterance that
  switches language mid-way is decoded once and may lose one language.
- Parakeet: no prompt, so `preceding_text` has no effect, and fusion cannot
  produce a term whose SentencePiece spelling the acoustics do not support
  ("Dockerfile" -> "Dockerfiler" without correction); the correction step
  only fixes spellings within its edit-distance thresholds.
- The repetition cutter (always on, also with `suppress_hallucinations = 0`)
  keeps one copy of a verbatim 8+-word run repeated inside one decode, also
  when the speaker really said it twice without a pause (jfk.wav twice in
  one window: one copy, both backends).
- whisper.cpp's `getenv("ANEFORGE_ENCODER")` in `whisper_init_state` lets the
  environment load an encoder on Apple arm64; unaffected elsewhere.
- GGML_ASSERT/GGML_ABORT inside ggml terminate the process; inputs are
  validated so they should be unreachable, but they cannot be caught.
- Stability is word-level; for scripts without spaces each CJK character is a
  word (works, but settles character by character).
- Hosts that never poll pause their sessions (by design); with DROP_OLDEST a
  host that pushes much faster than real time can lose most of its audio before
  the ingest thread sees it.
- GPU builds (`VOCARET_GPU=vulkan|cuda|metal`) are wired but untested.
- The energy VAD rejects whispered (unvoiced) speech when the guard is on.
- In `VAD_OFF` mode a DROP_OLDEST gap is not reflected in utterance times.
- Phrase commits (opt-in) cost 2-3 WER points on turbo/medium: a phrase is
  decoded without the audio before its cut (only the committed text as
  prompt) and seams still duplicate or garble words. Off by default.
- With a separate partial model nothing settles by agreement, so the stable
  prefix advances only when a phrase is committed.
- Language ID on a few seconds of audio with a reduced encoder context is
  unreliable for tiny (and turbo below 256 positions); a wrong first decision
  costs one re-decode, and a wrong decision that yields no text is retried in
  the other language. The decision is per utterance; mixed-language
  utterances get one language.
- Turbo alone pays the language pre-pass on its own 32-layer encoder
  (~1.4 s on 8 cores for a 3 s slice); with a base/small partial model the
  pre-pass runs on that model instead (~50-200 ms).
