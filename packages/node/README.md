# @vocaret/node

Runs the Vocaret speech-to-text engine from Node: an Electron main process, a
server, a script. You push microphone audio in and get typed events back:
live text while the user speaks, cleaned text at each pause.

The engine is native code. This package starts the prebuilt `vocaret-cli` as
a child process and talks to it over stdin and stdout, so there is no native
addon, nothing to compile on install, and nothing to rebuild when Electron
changes its Node version. Zero dependencies, ESM, Node 18 or later.

## Quick start

```sh
npm install @vocaret/node
npx @vocaret/node install      # the engine for this machine (5 MB) and a Parakeet model (415 MB)
```

```ts
import { Engine } from '@vocaret/node';

const engine = new Engine({ languages: ['en'] });   // finds what `install` downloaded
engine.on('event', (e) => {
  if (e.kind === 'partial' || e.kind === 'final') console.log(e.transcript);
});
await engine.start();

engine.pushAudio(pcm);   // Int16Array or Float32Array, mono, 16 kHz unless you set sampleRate
engine.finish();         // the user stopped: the last final arrives, then `finished`
```

To check the installation without writing code:

```sh
npx @vocaret/node transcribe recording.wav
```

## Getting the engine and the model

`npx @vocaret/node install` and the `install()` function do the same thing:
download the `vocaret-cli` build for the platform from the GitHub release
with this package's version, download a model, check both against their
SHA-256, and unpack them into one directory. What is already there is kept,
so calling `install()` at every application start costs nothing after the
first time.

```ts
import { Engine, install } from '@vocaret/node';

const { cli, model } = await install({
  dir: path.join(app.getPath('userData'), 'vocaret'),        // default: a per-user cache directory
  onProgress: ({ item, received, total }) => showProgress(item, received / total),
});
const engine = new Engine({ cli, model });
```

| `install()` option | default | |
|---|---|---|
| `dir` | `defaultDir()` | where to put everything: `VOCARET_HOME`, else `%LOCALAPPDATA%\vocaret`, `~/Library/Caches/vocaret` or `~/.cache/vocaret` |
| `model` | `PARAKEET_TDT_V3` | `{ url, sha256, file? }` for the model file your product ships from your own store, or `false` for the engine only |
| `engine` | `true` | `false` for the model only |
| `version` | this package's version | engine release, or `'latest'` |
| `platform`, `arch` | this machine | fetch the engine for another target, e.g. when packaging on CI |
| `mirror` | the GitHub release | URL of a directory that holds `SHA256SUMS` and the release archives, for your own artifact store |
| `onProgress` | none | `({ item: 'engine' \| 'model', file, received, total })` |

It resolves with `{ dir, cli, model }` and rejects with an `InstallError`
whose message names the download that failed. `installed(dir?)` returns the
same shape for what is already on disk, without touching the network.

The command takes the same options: `npx @vocaret/node install --dir <path>
--no-model --model-url <url> --model-sha256 <hex> --version <x.y.z|latest>
--platform <name> --arch <name> --mirror <url>`. `npx @vocaret/node where` prints
the paths as JSON.

**Which model.** The default download is NVIDIA Parakeet TDT 0.6B v3 (q4_k,
CC-BY-4.0: credit NVIDIA in what you ship). It is public and loads as it is.
The model this project recommends for a product is Parakeet Ultra q6_k: the
same speed, about one point of English word error rate better, and produced
once from public files. [models/README.md](../../models/README.md) explains
how; host the result and pass it as `model: { url, sha256 }`.

**Shipping it inside an application.** If you would rather bundle than
download at first run, fetch at build time and point the engine at the
directory:

```sh
npx @vocaret/node install --dir resources/vocaret --no-model      # per platform you ship
```

```ts
new Engine({ dir: path.join(process.resourcesPath, 'vocaret'), model: modelPath });
```

In Electron keep the directory outside the asar archive (`extraResources`).
On x86-64 the archive is the `dispatch` build: the executable and two engine
libraries next to it, so it starts on any CPU. Keep `bin/` together.

**Where `Engine` looks.** `cli`: the option, then the `VOCARET_CLI`
environment variable, then the engine in `dir` (default `defaultDir()`).
`model`: the option, then `VOCARET_MODEL`, then the model in `dir`. When
something is missing, `start()` rejects with a message that says which, and
how to get it.

## Live dictation

```ts
import { Engine } from '@vocaret/node';

const engine = new Engine({
  languages: ['en', 'de'],
  sampleRate: 16000,                     // of the audio you will push
});

engine.on('event', (e) => window.webContents.send('dictation:event', e));
engine.on('level', (l) => window.webContents.send('dictation:level', l));
engine.on('exit', (code) => console.error('engine stopped', code));

await engine.start();                    // loads the model; rejects with a message that says what is missing

ipcMain.on('dictation:audio', (_e, pcm: ArrayBuffer) => engine.pushAudio(pcm));
ipcMain.on('dictation:start', (_e, draft: string) =>
  engine.setContext({ precedingText: draft, vocabulary: currentTerms() }));
ipcMain.on('dictation:stop', () => engine.finish());
ipcMain.on('dictation:cancel', () => engine.cancel());
```

A take runs from the first audio to the `finished` event (after `finish()`)
or the `cancelled` event (after `cancel()`). After either, the session is
ready for the next take; audio pushed while the last final is still being
decoded is kept and starts the next take.

In the renderer, `@vocaret/composer` takes the events as they are
(`composer.handle(e)`) and `@vocaret/mic-button` takes the levels
(`mic.setLevel(l)`).

### Events

`engine.on('event', (e) => ...)`. Each has a `kind`:

| `kind` | when | what to do |
|---|---|---|
| `speech_start`, `speech_end` | an utterance begins or ends | optional UI |
| `partial` | live text, a few times a second | show `e.transcript` |
| `final` | an utterance is done | show `e.transcript`; apply `e.command` if there is one |
| `flushed` | answers one `flush()` | push-to-talk: the text for that press is in |
| `finished` | answers `finish()` | the take is complete |
| `cancelled` | answers `cancel()` | discard the take |
| `overrun` | audio was dropped (`e.dropped_ms`) | the machine cannot keep up |
| `error` | a decode failed (`e.message`) | the session stays usable |

Use `e.transcript`, the whole take so far, already joined across pauses and
cleaned. Its first `e.transcript_stable_bytes` bytes (UTF-8) will not change
any more; the rest is the utterance still being spoken. `splitTranscript(e)`
does that split for you and returns `{ settled, live }`. `e.text` is one
utterance on its own. On a `final`, `e.words` has per-word timings,
confidence and flags, and `e.verbatim_text` is the text before cleanup. Field
names are those of the C API (`vocaret_event` in
[vocaret.h](../../native/include/vocaret.h)), where each is documented.

The numeric fields have named values:

| field | constants |
|---|---|
| `e.command` | `Command.NewLine`, `NewParagraph`, `Undo`, `Replace`, `Delete`, `DeleteLastWord`, `DeleteLastSentence`, `BulletList`, `NumberedList`, `Send`, `Clear` |
| `e.join` | `Join.First`, `Sentence`, `Continue`, `None`, `Replace` (this final replaces the one before it) |
| `word.flags` | `WordFlag.Vocabulary`, `Uncertain`, `Removed` (bits) |

### Options

| option | default | |
|---|---|---|
| `model` | `VOCARET_MODEL`, then what `install()` downloaded | path to the model file |
| `cli` | `VOCARET_CLI`, then what `install()` downloaded | path to `vocaret-cli` |
| `dir` | `defaultDir()` | the directory `install()` filled, used when `cli` or `model` is not given |
| `languages` | `['en']` | the languages the user speaks |
| `sampleRate` | `16000` | Hz of the audio you push; the engine resamples |
| `cleanup` | `'default'` | `'default'`, `'off'`, or a list of rules: `fillers`, `repeats`, `hygiene`, `self` (self-correction), `symbols` (spoken symbols), `commands` (voice commands), `punct` (spoken punctuation), `numbers` |
| `pushToTalk` | `false` | no automatic end of utterance; you end it with `flush()` |
| `wordDetails` | `true` | `words` on finals |
| `partials` | `true` | live text; `false` = finals only |
| `warmup` | `true` | one short decode while loading, so the first utterance is not slower |
| `threads` | physical cores, at most 8 | lower it if the machine runs other heavy work |
| `vocabulary` | none | terms the user is likely to say, as they should be written |
| `args` | none | extra `vocaret-cli stream` arguments |

### Methods

| | |
|---|---|
| `start(): Promise<ReadyInfo>` | start the process and load the model. Rejects with an `EngineStartError` when the binary or the model is missing or the engine refuses the options |
| `pushAudio(pcm)` | mono audio: `Int16Array`, `Float32Array` (-1..1), or bytes of little-endian int16 (`ArrayBuffer`, `Buffer`). Any block size |
| `setContext({ precedingText, vocabulary })` | what your application knows: the draft before the caret and the likely terms (at most 1000, of at most 256 bytes each). Call it when they change |
| `finish()` | the user stopped: the last final arrives, then `finished` |
| `flush()` | end the utterance in progress now and keep the take open; `flushed` answers |
| `cancel()` | abort the take; `cancelled` arrives |
| `reset()` | drop everything and start a new take |
| `stop(): Promise<void>` | end the process |
| `on(type, fn)` | subscribe to `ready`, `event`, `level`, `rejected`, `log` (the engine's stderr lines) or `exit`; returns a function that unsubscribes |
| `running`, `info` | whether it is ready, and what it reported when it became ready |

Calls made while the engine is not running are ignored, so a renderer that
keeps sending audio after a crash does no harm. Listen to `exit` to restart.

`rejected` tells you about a call the session refused: `{ command, status,
message }`, for example a `flush()` sent while the take is already finishing.
The event that would have answered the call (`flushed`, `finished`) does not
come, so a host that waits for one should stop waiting.

## Push-to-talk

```ts
const engine = new Engine({ pushToTalk: true });
await engine.start();
// key down: start sending audio.  key up:
engine.flush();          // the final for this press arrives at once, then `flushed`
```

With `pushToTalk` nothing ends an utterance except `flush()` and `finish()`,
so there is no wait for a silence.

## One file

```ts
import { transcribeFile } from '@vocaret/node';

const { transcript } = await transcribeFile('meeting.wav', { languages: ['en'] });
```

Reads 16, 24 or 32-bit PCM and float WAV at any sample rate. It takes the
same `cli`, `model` and `dir` options as `Engine`.

## Capturing the microphone in a browser or renderer

The engine takes PCM; the page has to produce it. The playground's
[capture-worklet.js](../../apps/playground/src/capture-worklet.js) and the
`startMic` function in its
[main.ts](../../apps/playground/src/main.ts) are a complete example: an
`AudioContext` at 16 kHz, an `AudioWorklet` that posts 100 ms blocks of
int16, about forty lines in all.

## Testing without a model

A model path that starts with `fake:` selects the engine's built-in test
backend: `new Engine({ model: 'fake:hello world' })` "hears" the words
after the colon in any audio that is not silence. This package's own tests use it.

## License

Apache-2.0. The engine it runs links MIT-licensed code; ship
`share/licenses/vocaret/` from the release archive with it (it is in the
directory `install()` unpacks). Model weights are licensed separately.
