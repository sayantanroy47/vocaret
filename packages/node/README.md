# @vocaret/node

Runs the Vocaret speech-to-text engine from Node: an Electron main process, a
server, a script. You push microphone audio in and get typed events back:
live text while the user speaks, cleaned text at each pause.

The engine is native code. This package starts the prebuilt `vocaret-cli` as
a child process and talks to it over stdin and stdout, so there is no native
addon, nothing to compile on install, and nothing to rebuild when Electron
changes its Node version. Zero dependencies, ESM, Node 18 or later.

```sh
npm install @vocaret/node
```

## What you need next to it

1. **`vocaret-cli`** for each platform you ship: it is in `bin/` of the
   archives attached to every
   [release](https://github.com/sayantanroy47/vocaret/releases). On x86-64
   take the `dispatch` archive and ship the whole `bin/` directory (the
   executable and the two engine libraries next to it); it then starts on any
   CPU.
2. **A model file.** [models/README.md](../../models/README.md) names the
   recommended one.

In Electron, put both outside the asar archive (`extraResources`) and build
the paths from `process.resourcesPath`.

## Live dictation

```ts
import { Engine } from '@vocaret/node';

const engine = new Engine({
  cli: path.join(process.resourcesPath, 'vocaret', 'bin', 'vocaret-cli'),
  model: path.join(app.getPath('userData'), 'ggml-parakeet-ultra-q6_k.bin'),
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
any more; the rest is the utterance still being spoken. `e.text` is one
utterance on its own. On a `final`, `e.words` has per-word timings,
confidence and flags, and `e.verbatim_text` is the text before cleanup. Field
names are those of the C API (`vocaret_event` in
[vocaret.h](../../native/include/vocaret.h)), where each is documented.

### Options

| option | default | |
|---|---|---|
| `model` | required | path to the model file |
| `cli` | `VOCARET_CLI` env | path to `vocaret-cli` |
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
| `setContext({ precedingText, vocabulary })` | what your application knows: the draft before the caret and the likely terms. Call it when they change |
| `finish()` | the user stopped: the last final arrives, then `finished` |
| `flush()` | end the utterance in progress now and keep the take open; `flushed` answers |
| `cancel()` | abort the take; `cancelled` arrives |
| `reset()` | drop everything and start a new take |
| `stop(): Promise<void>` | end the process |
| `on(type, fn)` | subscribe to `ready`, `event`, `level`, `log` (the engine's stderr lines) or `exit`; returns a function that unsubscribes |
| `running`, `info` | whether it is ready, and what it reported when it became ready |

Calls made while the engine is not running are ignored, so a renderer that
keeps sending audio after a crash does no harm. Listen to `exit` to restart.

## Push-to-talk

```ts
const engine = new Engine({ cli, model, pushToTalk: true });
await engine.start();
// key down: start sending audio.  key up:
engine.flush();          // the final for this press arrives at once, then `flushed`
```

With `pushToTalk` nothing ends an utterance except `flush()` and `finish()`,
so there is no wait for a silence.

## One file

```ts
import { transcribeFile } from '@vocaret/node';

const { transcript } = await transcribeFile('meeting.wav', { cli, model, languages: ['en'] });
```

Reads 16, 24 or 32-bit PCM and float WAV at any sample rate.

## Capturing the microphone in a browser or renderer

The engine takes PCM; the page has to produce it. The playground's
[capture-worklet.js](../../apps/playground/src/capture-worklet.js) and the
`startMic` function in its
[main.ts](../../apps/playground/src/main.ts) are a complete example: an
`AudioContext` at 16 kHz, an `AudioWorklet` that posts 100 ms blocks of
int16, about forty lines in all.

## Testing without a model

A model path that starts with `fake:` selects the engine's built-in test
backend: `new Engine({ cli, model: 'fake:hello world' })` "hears" the words
after the colon in any audio that is not silence. This package's own tests use it.

## License

Apache-2.0. The engine it runs links MIT-licensed code; ship
`share/licenses/vocaret/` from the release archive with it. Model weights are
licensed separately.
