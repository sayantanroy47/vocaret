import './style.css';
import '@parlance/mic-button/define';
import type { MicState } from '@parlance/mic-button';
import { Composer, type Effect } from '@parlance/composer';

// ---------------------------------------------------------------- types ----

interface EngineWord {
  text: string;
  start_ms: number;
  end_ms: number;
  confidence: number;
  flags: number;
  original?: string;
}
interface EngineEvent {
  type: 'event';
  kind: 'speech_start' | 'partial' | 'speech_end' | 'final' | 'finished' | 'flushed' | 'cancelled' | 'overrun' | 'error';
  utterance: number;
  text: string;
  verbatim_text?: string;
  transcript?: string;
  transcript_stable_bytes?: number;
  join?: number;
  decode_ms: number;
  latency_ms: number;
  audio_start_ms: number;
  audio_end_ms: number;
  language: string;
  message?: string;
  words?: EngineWord[];
  command?: number;
  command_target?: string;
  command_replacement?: string;
  command_said?: string;
}
type Line =
  | EngineEvent
  | { type: 'ready'; backend: string; model_type: string; model_load_ms: number }
  | { type: 'level'; state: number; rms: number; peak: number; speech_prob: number; bands: number[] }
  | { type: 'log'; text: string }
  | { type: 'fatal'; message: string }
  | { type: 'exit'; code: number | null };

const FLAG_VOCAB = 1;
const FLAG_UNCERTAIN = 2;
const FLAG_REMOVED = 4;
const JOIN = ['first', 'sentence', 'continue', 'none', 'replace'];
const COMMANDS = ['', 'new line', 'new paragraph', 'undo', 'replace', 'delete', 'delete last word', 'delete last sentence',
  'bulleted list', 'numbered list', 'send', 'clear'];

const DEFAULT_VOCAB = ['Redis', 'Postgres', 'kubectl', 'useState', 'useReducer', 'composer.tsx', '/compact', '@reviewer', '@planner', 'payments-svc'];

// ----------------------------------------------------------------- dom -----

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const mic = $<HTMLElement & { state: MicState; setLevel(l: object): void }>('mic');
const draft = $<HTMLTextAreaElement>('draft');
const live = $('live');
const status = $('status');
const engineStatus = $('engine-status');
const send = $<HTMLButtonElement>('send');
const thread = $('thread');
const vocabEl = $<HTMLTextAreaElement>('vocab');
const log = $('log');
const lang = $<HTMLSelectElement>('lang');

vocabEl.value = localStorage.getItem('parlance.vocab') ?? DEFAULT_VOCAB.join('\n');

// --------------------------------------------------------------- engine ----

let engineReady = false;
const post = (path: string, body: BodyInit, type = 'application/json') =>
  fetch(path, { method: 'POST', body, headers: { 'Content-Type': type } });

// Audio must reach the engine in order: one request at a time.
let audioChain: Promise<unknown> = Promise.resolve();
const pushAudio = (pcm: ArrayBuffer) => {
  audioChain = audioChain.then(() => post('/api/audio', pcm, 'application/octet-stream')).catch(() => {});
};

const vocabTerms = () => vocabEl.value.split('\n').map((s) => s.trim()).filter(Boolean);

const events = new EventSource('/api/events');
events.onmessage = (m) => {
  let line: Line;
  try {
    line = JSON.parse(m.data);
  } catch {
    return;
  }
  switch (line.type) {
    case 'ready':
      engineReady = true;
      engineStatus.dataset.state = 'ready';
      engineStatus.textContent = `${line.backend} · ${line.model_type} · loaded in ${line.model_load_ms} ms`;
      setIdle();
      break;
    case 'fatal':
      engineReady = false;
      engineStatus.dataset.state = 'error';
      engineStatus.textContent = line.message;
      mic.state = 'disabled';
      break;
    case 'exit':
      engineReady = false;
      engineStatus.dataset.state = 'starting';
      engineStatus.textContent = 'Engine restarting…';
      mic.state = 'disabled';
      rec?.stopCapture?.();
      rec = null;
      composer.handle({ kind: 'cancelled' });
      break;
    case 'level':
      if (rec) {
        mic.setLevel({ rms: line.rms, peak: line.peak, speechProb: line.speech_prob, bands: line.bands });
        if (!rec.stopping) mic.state = line.state === 1 ? 'speech' : line.state === 2 ? 'finalizing' : 'listening';
      }
      break;
    case 'event':
      onEvent(line);
      break;
  }
};
events.onerror = () => {
  engineStatus.dataset.state = 'error';
  engineStatus.textContent = 'Lost the dev server';
};

// ----------------------------------------------------------------- takes ----
//
// A take runs from mic-on to FINISHED. The Composer (@parlance/composer) puts
// its text at the caret, applies voice commands to the draft and underlines
// what the engine was unsure of or rewrote; this page handles the audio.

interface Recording {
  stopping: boolean;
  source: 'mic' | 'file';
  stopCapture?: () => void;
}
let rec: Recording | null = null;

let statusTimer: ReturnType<typeof setTimeout> | null = null;
function flash(text: string) {
  status.textContent = text;
  if (statusTimer) clearTimeout(statusTimer);
  statusTimer = setTimeout(() => {
    if (status.textContent === text) status.textContent = rec ? (rec.source === 'mic' ? 'Listening' : 'Playing test audio') : '';
  }, 4000);
}

const composer = new Composer(draft, {
  vocabulary: () => vocabTerms(),
  onSend: () => {
    sendMessage(true);
    stopTake();
  },
  onEffect: (fx: Effect) => fx.command && flash(fx.command.applied ? fx.command.label : `${fx.command.label}: dictated it instead`),
});

function startTake(source: Recording['source']) {
  rec = { stopping: false, source };
  composer.startTake();
  const caret = draft.selectionStart ?? draft.value.length;
  void post('/api/context', JSON.stringify({ context: draft.value.slice(0, caret), vocab: vocabTerms() }));
  live.innerHTML = '';
  mic.state = 'listening';
  status.textContent = source === 'mic' ? 'Listening' : 'Playing test audio';
}

function stopTake() {
  if (!rec || rec.stopping) return;
  rec.stopping = true;
  rec.stopCapture?.();
  mic.state = 'finalizing';
  status.textContent = 'Finishing…';
  // Let queued audio reach the engine first.
  audioChain = audioChain.then(() => post('/api/control', JSON.stringify({ cmd: 'finish' })));
}

function setIdle() {
  mic.state = engineReady ? 'idle' : 'disabled';
  status.textContent = engineReady ? '' : 'Engine not ready';
}

/** What the engine heard this take: settled text normal, the live tail dimmed. */
function caption(transcript: string, stable: number) {
  const enc = new TextEncoder().encode(transcript);
  const s = new TextDecoder().decode(enc.slice(0, stable));
  live.innerHTML = '';
  const a = document.createElement('span');
  a.textContent = s;
  const b = document.createElement('span');
  b.className = 'tail';
  b.textContent = transcript.slice(s.length);
  live.append(a, b);
}

function onEvent(e: EngineEvent) {
  if (e.kind === 'partial' || e.kind === 'final') {
    if (rec) composer.handle(e);
    caption(e.transcript ?? '', e.transcript_stable_bytes ?? 0);
    send.disabled = !draft.value.trim();
  }
  if (e.kind === 'final') addFinal(e);
  if (e.kind === 'error') status.textContent = `Engine error: ${e.message}`;
  if (e.kind === 'finished' || e.kind === 'cancelled') {
    composer.handle(e);
    rec = null;
    live.innerHTML = '';
    setIdle();
    draft.focus();
  }
}

// ------------------------------------------------------------ capture ----

async function startMic() {
  const stream = await navigator.mediaDevices.getUserMedia({
    audio: { channelCount: 1, echoCancellation: true, noiseSuppression: true, autoGainControl: true },
  });
  const ctx = new AudioContext({ sampleRate: 16000 });
  const release = () => {
    stream.getTracks().forEach((t) => t.stop());
    if (ctx.state !== 'closed') void ctx.close();
  };
  try {
    // The engine is told 16 kHz; a context at another rate would be heard at the wrong speed.
    if (ctx.sampleRate !== 16000) throw new Error(`The audio context runs at ${ctx.sampleRate} Hz, not 16000`);
    await ctx.audioWorklet.addModule(new URL('./capture-worklet.js', import.meta.url));
    const src = ctx.createMediaStreamSource(stream);
    const node = new AudioWorkletNode(ctx, 'pcm-capture', { processorOptions: { chunk: 1600 } });
    const mute = ctx.createGain();
    mute.gain.value = 0;
    src.connect(node).connect(mute).connect(ctx.destination);
    await ctx.resume(); // created after an await: the browser may have left it suspended
    node.port.onmessage = (m) => rec && !rec.stopping && pushAudio(m.data as ArrayBuffer);
    return () => {
      node.port.onmessage = null;
      release();
    };
  } catch (err) {
    release(); // the microphone must not stay open when setup fails
    throw err;
  }
}

/** Decode any audio file to 16 kHz mono int16. */
async function decodeTo16k(buf: ArrayBuffer): Promise<Int16Array> {
  const tmp = new AudioContext();
  const audio = await tmp.decodeAudioData(buf);
  void tmp.close();
  const off = new OfflineAudioContext(1, Math.ceil(audio.duration * 16000), 16000);
  const src = off.createBufferSource();
  src.buffer = audio;
  src.connect(off.destination);
  src.start();
  const out = (await off.startRendering()).getChannelData(0);
  const pcm = new Int16Array(out.length);
  for (let i = 0; i < out.length; i++) pcm[i] = Math.max(-1, Math.min(1, out[i])) * 0x7fff;
  return pcm;
}

/** Feed a clip at real time, then 1.2 s of silence, then finish. */
async function playClip(buf: ArrayBuffer) {
  if (rec || !engineReady) return;
  const pcm = await decodeTo16k(buf);
  startTake('file');
  let stopped = false;
  rec!.stopCapture = () => (stopped = true);
  const silence = new Int16Array(16000 * 1.2);
  const all = new Int16Array(pcm.length + silence.length);
  all.set(pcm);
  const t0 = performance.now();
  for (let i = 0; i < all.length && !stopped; i += 1600) {
    pushAudio(all.slice(i, i + 1600).buffer);
    const due = t0 + ((i + 1600) / 16000) * 1000;
    await new Promise((r) => setTimeout(r, Math.max(0, due - performance.now())));
  }
  stopTake();
}

// ----------------------------------------------------------------- ui -----

async function toggle() {
  if (!engineReady) return;
  if (rec) return stopTake();
  startTake('mic');
  try {
    const stop = await startMic();
    const r = rec as Recording | null; // set by startTake; may have ended while the mic opened
    if (r && !r.stopping) r.stopCapture = stop;
    else stop(); // already stopped (or finished): nobody would call it later
  } catch (err) {
    rec = null;
    composer.handle({ kind: 'cancelled' });
    mic.state = 'error';
    status.textContent = (err as Error).name === 'NotAllowedError' ? 'Microphone permission was denied' : String(err);
  }
}

mic.addEventListener('toggle', () => void toggle());
window.addEventListener('keydown', (e) => {
  if (e.altKey && e.code === 'Space') {
    e.preventDefault();
    if (!e.repeat) void toggle(); // holding the keys must not toggle on every repeat
  }
});

function sendMessage(byVoice = false) {
  const text = draft.value.trim();
  if (!text || (rec && !byVoice)) return;
  const li = document.createElement('li');
  li.className = 'msg';
  li.textContent = text;
  thread.append(li);
  li.scrollIntoView({ block: 'end' });
  draft.value = '';
  draft.dispatchEvent(new Event('input', { bubbles: true }));
  send.disabled = true;
}
send.addEventListener('click', () => sendMessage());
draft.addEventListener('input', () => (send.disabled = !draft.value.trim()));
draft.addEventListener('keydown', (e) => {
  if (e.key === 'Enter' && !e.shiftKey && !e.isComposing) { // Enter also commits IME text
    e.preventDefault();
    sendMessage();
  }
});

vocabEl.addEventListener('change', () => {
  localStorage.setItem('parlance.vocab', vocabEl.value);
  void post('/api/context', JSON.stringify({ context: draft.value, vocab: vocabTerms() }));
});

const applySettings = () => {
  const rules = [...document.querySelectorAll<HTMLInputElement>('#toggles input')]
    .filter((i) => i.checked)
    .flatMap((i) => i.dataset.rule!.split(','));
  const cleanup = rules.length ? ['hygiene', ...rules].join(',') : 'off';
  engineReady = false;
  mic.state = 'disabled';
  engineStatus.dataset.state = 'starting';
  engineStatus.textContent = 'Restarting engine…';
  void post('/api/settings', JSON.stringify({ cleanup, lang: lang.value }));
};
document.querySelectorAll('#toggles input').forEach((i) => i.addEventListener('change', applySettings));
lang.addEventListener('change', applySettings);

document.querySelectorAll<HTMLButtonElement>('[data-sample]').forEach((b) =>
  b.addEventListener('click', async () => {
    const buf = await fetch(`/samples/${b.dataset.sample}`).then((r) => r.arrayBuffer());
    void playClip(buf);
  }),
);
$<HTMLInputElement>('wavfile').addEventListener('change', async (e) => {
  const f = (e.target as HTMLInputElement).files?.[0];
  if (f) void playClip(await f.arrayBuffer());
  (e.target as HTMLInputElement).value = '';
});

$('clear-log').addEventListener('click', () => (log.innerHTML = ''));

// ------------------------------------------------------------- finals log --

function addFinal(e: EngineEvent) {
  const li = document.createElement('li');
  const head = document.createElement('div');
  head.className = 'head';
  const join = JOIN[e.join ?? 0] ?? String(e.join);
  head.innerHTML = `<span class="join ${join}">${join}</span><span class="meta">utt ${e.utterance} · ${e.language || '–'} · decode ${e.decode_ms} ms · latency ${e.latency_ms} ms</span>`;
  li.append(head);

  const text = document.createElement('div');
  text.className = 'text';
  text.textContent = e.text || (e.command ? '' : '(no text)');
  if (e.text || !e.command) li.append(text);
  if (e.command) {
    const c = document.createElement('div');
    c.className = 'command';
    const name = COMMANDS[e.command] ?? `command ${e.command}`;
    c.textContent = `⌘ ${name}${e.command_target ? `: “${e.command_target}”` : ''}${e.command_replacement ? ` → “${e.command_replacement}”` : ''}`;
    li.append(c);
  }

  if (e.verbatim_text && e.verbatim_text !== e.text) {
    const v = document.createElement('div');
    v.className = 'verbatim';
    v.textContent = `heard: ${e.verbatim_text}`;
    li.append(v);
  }
  if (e.words?.length) {
    const w = document.createElement('div');
    w.className = 'words';
    for (const word of e.words) {
      const s = document.createElement('span');
      s.className = 'w';
      if (word.flags & FLAG_VOCAB) s.classList.add('vocab');
      if (word.flags & FLAG_UNCERTAIN) s.classList.add('uncertain');
      if (word.flags & FLAG_REMOVED) s.classList.add('removed');
      s.textContent = word.text;
      s.title = `${(word.confidence * 100).toFixed(0)}% · ${word.start_ms}–${word.end_ms} ms${word.original ? ` · heard “${word.original}”` : ''}`;
      if (word.original) s.classList.add('changed');
      w.append(s);
    }
    li.append(w);
  }
  log.prepend(li);
}

setIdle();
