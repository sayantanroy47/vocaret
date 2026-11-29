import './style.css';
import '@vocaret/mic-button/define';
import type { MicState } from '@vocaret/mic-button';
import { Composer, type Effect } from '@vocaret/composer';
import type { CleanupRule, EngineEvent, Level, ReadyInfo } from '@vocaret/node';

// Everything the dev server sends (see ../engine.ts).
type Line =
  | { type: 'status'; state: 'starting' }
  | { type: 'status'; state: 'ready'; info: ReadyInfo; model: string }
  | { type: 'status'; state: 'missing'; message: string; fix: string }
  | { type: 'status'; state: 'stopped'; message: string }
  | ({ type: 'event' } & EngineEvent)
  | ({ type: 'level' } & Level)
  | { type: 'log'; text: string };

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
const hold = $<HTMLButtonElement>('hold');
const thread = $('thread');
const vocabEl = $<HTMLTextAreaElement>('vocab');
const log = $('log');
const stats = $('stats');
const lang = $<HTMLSelectElement>('lang');
const mode = $<HTMLSelectElement>('mode');
const allEvents = $<HTMLInputElement>('all-events');

vocabEl.value = localStorage.getItem('vocaret.vocab') ?? DEFAULT_VOCAB.join('\n');
const vocabTerms = () => vocabEl.value.split('\n').map((s) => s.trim()).filter(Boolean);
const pushToTalk = () => mode.value === 'ptt';

// --------------------------------------------------------------- engine ----

let engineReady = false;
const post = (path: string, body: BodyInit, type = 'application/json') =>
  fetch(path, { method: 'POST', body, headers: { 'Content-Type': type } });

// Audio must reach the engine in order: one request at a time.
let audioChain: Promise<unknown> = Promise.resolve();
const pushAudio = (pcm: ArrayBuffer) => {
  audioChain = audioChain.then(() => post('/api/audio', pcm, 'application/octet-stream')).catch(() => {});
};
/** Sent after the audio that is already queued. */
const control = (cmd: 'finish' | 'flush' | 'cancel') => {
  audioChain = audioChain.then(() => post('/api/control', JSON.stringify({ cmd }))).catch(() => {});
};

const events = new EventSource('/api/events');
events.onmessage = (m) => {
  let line: Line;
  try {
    line = JSON.parse(m.data);
  } catch {
    return;
  }
  if (line.type === 'status') onStatus(line);
  else if (line.type === 'level') onLevel(line);
  else if (line.type === 'event') onEvent(line);
};
events.onerror = () => {
  engineReady = false;
  engineStatus.dataset.state = 'error';
  engineStatus.textContent = 'Lost the dev server';
  abandonTake();
  setIdle();
};

function onStatus(s: Extract<Line, { type: 'status' }>) {
  engineReady = s.state === 'ready';
  const setup = $('setup');
  setup.hidden = s.state === 'ready' || s.state === 'starting';
  if (s.state === 'ready') {
    engineStatus.dataset.state = 'ready';
    engineStatus.textContent = `${s.model} · ${s.info.backend} · loaded in ${s.info.modelLoadMs} ms`;
  } else if (s.state === 'starting') {
    engineStatus.dataset.state = 'starting';
    engineStatus.textContent = 'Starting engine…';
  } else {
    engineStatus.dataset.state = 'error';
    engineStatus.textContent = s.state === 'missing' ? 'Setup needed' : 'Engine stopped';
    $('setup-message').textContent = s.message;
    $('setup-fix').textContent = s.state === 'missing' ? s.fix : '';
  }
  // Whatever was running belonged to the previous engine process.
  if (!engineReady) abandonTake();
  setIdle();
}

function onLevel(l: Level) {
  if (!rec) return;
  mic.setLevel({ rms: l.rms, peak: l.peak, speechProb: l.speechProb, bands: l.bands });
  if (!rec.stopping) mic.state = l.state === 'speech' ? 'speech' : l.state === 'finalizing' ? 'finalizing' : 'listening';
}

// ----------------------------------------------------------------- takes ----
//
// A take runs from mic-on to FINISHED. The Composer (@vocaret/composer) puts
// its text at the caret, applies voice commands to the draft and underlines
// what the engine was unsure of or rewrote; this page handles the audio.

interface Recording {
  stopping: boolean;
  source: 'mic' | 'file';
  /** Push-to-talk: audio is only sent while the key or button is held. */
  talking: boolean;
  startedAt: number;
  firstPartialAt: number | null;
  stopCapture?: () => void;
}
let rec: Recording | null = null;
/** `rec` as it is now. Through a function, so that TypeScript does not assume it is unchanged across an await. */
const current = (): Recording | null => rec;

let statusTimer: ReturnType<typeof setTimeout> | null = null;
const restingStatus = () =>
  !rec ? '' : rec.source === 'file' ? 'Playing test audio' : pushToTalk() ? 'Session open: hold Ctrl+Space or the button to talk' : 'Listening';
function flash(text: string) {
  status.textContent = text;
  if (statusTimer) clearTimeout(statusTimer);
  statusTimer = setTimeout(() => {
    if (status.textContent === text) status.textContent = restingStatus();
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
  rec = { stopping: false, source, talking: false, startedAt: performance.now(), firstPartialAt: null };
  composer.startTake();
  const caret = draft.selectionStart ?? draft.value.length;
  void post('/api/context', JSON.stringify({ context: draft.value.slice(0, caret), vocab: vocabTerms() }));
  live.innerHTML = '';
  stats.textContent = '';
  mic.state = 'listening';
  status.textContent = restingStatus();
}

function stopTake() {
  if (!rec || rec.stopping) return;
  rec.stopping = true;
  rec.stopCapture?.();
  mic.state = 'finalizing';
  status.textContent = 'Finishing…';
  control('finish');
}

/** The engine went away or the take failed to start: drop it without waiting for FINISHED. */
function abandonTake() {
  if (!rec) return;
  rec.stopCapture?.();
  rec = null;
  composer.handle({ kind: 'cancelled' });
  live.innerHTML = '';
}

function setIdle() {
  if (rec) return;
  mic.state = engineReady ? 'idle' : 'disabled';
  status.textContent = engineReady ? '' : 'Engine not ready';
  hold.hidden = !pushToTalk();
}

/** What the engine heard this take: settled text normal, the live tail dimmed. */
function caption(transcript: string, stableBytes: number) {
  const settled = new TextDecoder().decode(new TextEncoder().encode(transcript).slice(0, stableBytes));
  live.innerHTML = '';
  const a = document.createElement('span');
  a.textContent = settled;
  const b = document.createElement('span');
  b.className = 'tail';
  b.textContent = transcript.slice(settled.length);
  live.append(a, b);
}

function onEvent(e: EngineEvent) {
  addEvent(e);
  if (e.kind === 'partial' || e.kind === 'final') {
    if (rec) {
      rec.firstPartialAt ??= performance.now();
      composer.handle(e);
    }
    caption(e.transcript ?? '', e.transcript_stable_bytes ?? 0);
    send.disabled = !draft.value.trim();
  }
  if (e.kind === 'final' && rec) {
    const first = rec.firstPartialAt ? `first text after ${((rec.firstPartialAt - rec.startedAt) / 1000).toFixed(2)} s · ` : '';
    stats.textContent = `${first}last final: decode ${e.decode_ms} ms, ${e.latency_ms} ms after the pause`;
  }
  if (e.kind === 'error') status.textContent = `Engine error: ${e.message}`;
  if (e.kind === 'overrun') flash(`Audio was dropped (${e.dropped_ms} ms): the engine could not keep up`);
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
  if (!navigator.mediaDevices?.getUserMedia) {
    throw new Error('This page cannot use the microphone here. Open it at http://localhost:5181 (browsers only allow microphones on localhost or https).');
  }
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
    node.port.onmessage = (m) => {
      if (rec && !rec.stopping && (!pushToTalk() || rec.talking)) pushAudio(m.data as ArrayBuffer);
    };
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
  let audio: AudioBuffer;
  try {
    audio = await tmp.decodeAudioData(buf);
  } finally {
    void tmp.close();
  }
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
async function playClip(load: () => Promise<ArrayBuffer>) {
  if (!engineReady) return flash('The engine is not ready yet');
  if (rec) return flash('A take is running: stop it first');
  let pcm: Int16Array;
  try {
    pcm = await decodeTo16k(await load());
  } catch {
    return flash('That file could not be read as audio');
  }
  if (current() || !engineReady) return; // something else started while the file was decoding
  startTake('file');
  const take = current();
  let stopped = false;
  take!.stopCapture = () => (stopped = true);
  const all = new Int16Array(pcm.length + 16000 * 1.2);
  all.set(pcm);
  const t0 = performance.now();
  for (let i = 0; i < all.length && !stopped; i += 1600) {
    pushAudio(all.slice(i, i + 1600).buffer);
    const due = t0 + ((i + 1600) / 16000) * 1000;
    await new Promise((r) => setTimeout(r, Math.max(0, due - performance.now())));
  }
  if (current() === take) stopTake();
}

// ----------------------------------------------------------------- ui -----

async function toggle() {
  if (!engineReady) return flash('The engine is not ready yet');
  if (rec) return stopTake();
  startTake('mic');
  const take = current();
  try {
    const stop = await startMic();
    // The take may have ended while the microphone opened.
    if (take && current() === take && !take.stopping) take.stopCapture = stop;
    else stop();
  } catch (err) {
    if (current() === take) {
      rec = null;
      composer.handle({ kind: 'cancelled' });
      control('cancel');
    }
    mic.state = 'error';
    status.textContent = (err as Error).name === 'NotAllowedError' ? 'Microphone permission was denied' : (err as Error).message;
  }
}

mic.addEventListener('toggle', () => void toggle());

// Push-to-talk: audio flows while the key or button is down; releasing it
// flushes, so the final arrives at once instead of after the silence wait.
function talk(on: boolean) {
  if (!pushToTalk() || !rec || rec.stopping || rec.source !== 'mic' || rec.talking === on) return;
  rec.talking = on;
  hold.classList.toggle('down', on);
  status.textContent = on ? 'Talking…' : restingStatus();
  if (!on) control('flush');
}
hold.addEventListener('pointerdown', () => talk(true));
hold.addEventListener('pointerup', () => talk(false));
hold.addEventListener('pointerleave', () => talk(false));

window.addEventListener('keydown', (e) => {
  if (!e.ctrlKey || e.code !== 'Space') return;
  e.preventDefault();
  if (e.repeat) return; // holding the keys must not toggle on every repeat
  if (pushToTalk() && rec) talk(true);
  else void toggle();
});
window.addEventListener('keyup', (e) => {
  if (e.code === 'Space' || e.key === 'Control') talk(false);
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
  localStorage.setItem('vocaret.vocab', vocabEl.value);
  void post('/api/context', JSON.stringify({ context: draft.value, vocab: vocabTerms() }));
  showCode();
});

// ------------------------------------------------------------- settings ----

function cleanupRules(): CleanupRule[] {
  const rules = [...document.querySelectorAll<HTMLInputElement>('#toggles input')]
    .filter((i) => i.checked)
    .flatMap((i) => i.dataset.rule!.split(',')) as CleanupRule[];
  return rules.length ? ['hygiene', ...rules] : [];
}

function hint() {
  $('hint').innerHTML = pushToTalk()
    ? 'Click the mic to open the session, then hold <kbd>Ctrl</kbd>+<kbd>Space</kbd> (or the “Hold to talk” button) while you speak. Each release is transcribed at once. Click the mic again to end.'
    : 'Click the mic (or press <kbd>Ctrl</kbd>+<kbd>Space</kbd>) and talk; click again to stop. Try “move sessions to Redis, no wait, Postgres”, “open source slash app dot tsx”, or a command on its own: “Replace Redis with Postgres.” Hover an underlined word for suggestions. No microphone? Use the test audio on the right.';
}

function applySettings() {
  // The engine restarts: a running take cannot continue in the new process.
  abandonTake();
  engineReady = false;
  setIdle();
  hint();
  showCode();
  void post('/api/settings', JSON.stringify({ cleanup: cleanupRules(), languages: lang.value.split(','), pushToTalk: pushToTalk() }));
}
document.querySelectorAll('#toggles input').forEach((i) => i.addEventListener('change', applySettings));
lang.addEventListener('change', applySettings);
mode.addEventListener('change', applySettings);
$('restart').addEventListener('click', applySettings);

// What an integrator would write for the settings chosen above.
let codeTab: 'node' | 'rust' = 'node';
function showCode() {
  const rules = cleanupRules();
  const defaults = ['hygiene', 'fillers', 'repeats', 'self', 'symbols', 'commands'];
  const isDefault = rules.length === defaults.length && defaults.every((r) => rules.includes(r as CleanupRule));
  const langs = lang.value.split(',');
  const vocab = vocabTerms().slice(0, 3);
  const q = (xs: string[]) => xs.map((x) => JSON.stringify(x)).join(', ');
  let code: string;
  if (codeTab === 'node') {
    const opts = [`  cli: process.env.VOCARET_CLI,`, `  model: 'ggml-parakeet-ultra-q6_k.bin',`, `  languages: [${q(langs)}],`];
    if (!isDefault) opts.push(`  cleanup: ${rules.length ? `[${q(rules)}]` : `'off'`},`);
    if (pushToTalk()) opts.push(`  pushToTalk: true,`);
    code = [
      `import { Engine } from '@vocaret/node';`,
      ``,
      `const engine = new Engine({`,
      ...opts,
      `});`,
      `engine.on('event', (e) => composer.handle(e));`,
      `engine.on('level', (l) => mic.setLevel(l));`,
      `await engine.start();`,
      vocab.length ? `engine.setContext({ vocabulary: [${q(vocab)}${vocabTerms().length > 3 ? ', …' : ''}] });` : ``,
      `engine.pushAudio(pcm);   // from your capture`,
      pushToTalk() ? `engine.flush();          // key released` : `engine.finish();         // user stopped`,
    ].filter((l, i, all) => l !== '' || all[i - 1] !== '').join('\n');
  } else {
    const flag: Record<string, string> = { fillers: 'fillers', repeats: 'repeats', hygiene: 'hygiene', self: 'self_correction',
      symbols: 'spoken_symbols', commands: 'commands', punct: 'spoken_punctuation', numbers: 'numbers' };
    const chain = [`    .with_sample_rate(48_000)`, `    .with_languages([${q(langs)}])`];
    if (vocab.length) chain.push(`    .with_vocabulary([${q(vocab)}${vocabTerms().length > 3 ? ', /* … */' : ''}])`);
    if (!rules.length) chain.push(`    .with_cleanup(Cleanup::Off)`);
    else if (!isDefault) {
      chain.push(`    .with_cleanup(Cleanup::Custom(CleanupFlags::NONE`, ...rules.map((r) => `        .with_${flag[r]}(true)`), `    ))`);
    }
    if (pushToTalk()) chain.push(`    .push_to_talk()`);
    code = [
      `let engine = Engine::new(EngineConfig::default())?;`,
      `let model = engine.load_model(&ModelConfig::new("stt", "ggml-parakeet-ultra-q6_k.bin"))?;`,
      `let config = SessionConfig::new(model.id())`,
      ...chain.slice(0, -1),
      `${chain[chain.length - 1]};`,
      `let session = engine.open_session(&config)?;`,
      ``,
      `session.push_audio(&samples)?;   // from your capture`,
      pushToTalk() ? `session.flush()?;                // key released` : `session.finish()?;               // user stopped`,
    ].join('\n');
  }
  $('code').textContent = code;
}
document.querySelectorAll<HTMLButtonElement>('#code-tabs .tab').forEach((b) =>
  b.addEventListener('click', () => {
    codeTab = b.dataset.code as 'node' | 'rust';
    document.querySelectorAll('#code-tabs .tab').forEach((t) => t.setAttribute('aria-pressed', String(t === b)));
    showCode();
  }),
);

// ---------------------------------------------------------- test audio ----

document.querySelectorAll<HTMLButtonElement>('[data-sample]').forEach((b) =>
  b.addEventListener('click', () => void playClip(() => fetch(`/samples/${b.dataset.sample}`).then((r) => r.arrayBuffer()))),
);
$<HTMLInputElement>('wavfile').addEventListener('change', (e) => {
  const input = e.target as HTMLInputElement;
  const f = input.files?.[0];
  if (f) void playClip(() => f.arrayBuffer());
  input.value = '';
});

// ------------------------------------------------------------ event log ----

$('clear-log').addEventListener('click', () => (log.innerHTML = ''));
allEvents.addEventListener('change', () => log.classList.toggle('all', allEvents.checked));

function addEvent(e: EngineEvent) {
  const li = document.createElement('li');
  li.className = e.kind === 'final' ? 'final' : 'minor';
  if (e.kind !== 'final') {
    // Partials replace each other: keep one line per utterance.
    if (e.kind === 'partial' && log.firstElementChild?.getAttribute('data-partial') === String(e.utterance)) log.firstElementChild.remove();
    if (e.kind === 'partial') li.dataset.partial = String(e.utterance);
    const detail = e.kind === 'partial' ? e.text : e.kind === 'error' ? e.message ?? '' : e.kind === 'overrun' ? `${e.dropped_ms} ms dropped` : '';
    li.innerHTML = `<span class="kind"></span><span class="meta"></span><span class="detail"></span>`;
    li.children[0].textContent = e.kind;
    li.children[1].textContent = e.utterance ? `utt ${e.utterance}` : '';
    li.children[2].textContent = detail;
    log.prepend(li);
    return;
  }
  const head = document.createElement('div');
  head.className = 'head';
  const join = JOIN[e.join ?? 0] ?? String(e.join);
  head.innerHTML = `<span class="join ${join}">${join}</span><span class="meta"></span>`;
  head.children[1].textContent = `utt ${e.utterance} · ${e.language || '–'} · decode ${e.decode_ms} ms · latency ${e.latency_ms} ms`;
  li.append(head);

  if (e.text || !e.command) {
    const text = document.createElement('div');
    text.className = 'text';
    text.textContent = e.text || '(no text)';
    li.append(text);
  }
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

hint();
showCode();
setIdle();
