import { useMemo, useRef, useState } from 'react';
import { decodeToPcm, httpEngine, webSpeechEngine, type DictationEvent, type SttEngine, type VocabEntry, type TraceStep } from '@parlance/core';
import { DictationOverlay, MicButton, useDictation } from '@parlance/react';

// Native Parakeet Ultra, served locally by apps/demo/server/parakeet-server.mjs.
const PARAKEET_URL = 'http://localhost:5180/transcribe';

const DEFAULT_VOCAB = `Redis
Postgres
kubectl
useState
useReducer
composer.tsx
@reviewer
@planner
/compact
payments-svc = payments service | payment service`;

const PRESETS: { label: string; say: string }[] = [
  { label: 'Self-correction', say: "Let's move sessions to readies~0.3[reedys], no wait, actually postgres~0.4." },
  { label: 'Vocabulary', say: 'Ask at reviewer to check Qabecl~0.08[Qubeckl|cube CTL] rollout for the payments service.' },
  { label: 'Identifier', say: 'Update the used~0.55[use] state hook in composer dot tsx.' },
  { label: 'Fillers', say: 'Um, so the the build is flaky~0.45[flakey|freaky] on, uh, CI.' },
  { label: 'Replace', say: 'Replace use state with use reducer.' },
  { label: 'Scratch that', say: 'Scratch that.' },
  { label: 'List', say: 'Before merging: run the tests, update the changelog and ping the planner. Make that a numbered list.' },
  { label: 'Send it', say: 'Send it.' },
];

function parseVocab(src: string): VocabEntry[] {
  return src
    .split('\n')
    .map((l) => l.trim())
    .filter(Boolean)
    .map((l) => {
      const [term, spoken] = l.split('=').map((s) => s.trim());
      return spoken ? { term, spoken: spoken.split('|').map((s) => s.trim()) } : term;
    });
}

type Msg = { id: number; text: string };

export function App() {
  const [engineKind, setEngineKind] = useState<'parakeet' | 'webspeech'>('parakeet');
  const engine: SttEngine = useMemo(
    () => (engineKind === 'parakeet' ? httpEngine({ url: PARAKEET_URL, id: 'parakeet' }) : webSpeechEngine()),
    [engineKind],
  );
  const [draft, setDraft] = useState('');
  const [messages, setMessages] = useState<Msg[]>([
    { id: 0, text: 'Hold ⌥ Space (or click the mic) and talk. Say “send it” to send, “scratch that” to undo, “replace X with Y” to edit.' },
  ]);
  const [vocabSrc, setVocabSrc] = useState(DEFAULT_VOCAB);
  const [say, setSay] = useState(PRESETS[0].say);
  const [log, setLog] = useState<{ trace: TraceStep[]; actions: string[]; timing?: string } | null>(null);
  const ref = useRef<HTMLTextAreaElement>(null);
  const draftRef = useRef(draft);
  draftRef.current = draft;
  const vocab = useMemo(() => parseVocab(vocabSrc), [vocabSrc]);

  const send = () => {
    const text = draftRef.current.trim();
    if (!text) return;
    setMessages((m) => [...m, { id: Date.now(), text }]);
    setDraft('');
  };

  const dictation = useDictation({
    target: ref,
    engine,
    vocabulary: vocab,
    onSubmit: send,
    hotkeys: { hold: 'Alt+Space', toggle: 'Mod+Shift+Space' },
    onEvent: (e: DictationEvent) => {
      if (e.type === 'utterance')
        setLog({
          trace: e.plan.trace,
          actions: e.plan.actions.map((a) => a.type),
          timing: e.decodeMs ? `${(e.audioMs! / 1000).toFixed(1)} s audio · decoded in ${Math.round(e.decodeMs)} ms` : undefined,
        });
    },
  });

  const feedSample = async (name: string) => {
    const buf = await fetch(`./samples/${name}`).then((r) => r.arrayBuffer());
    const pcm = await decodeToPcm(buf);
    ref.current?.focus();
    await dictation.controller?.feedAudio(pcm);
  };

  return (
    <div className="shell">
      <main className="chat">
        <header className="bar">
          <div className="brand">
            <span className="dot" /> Parlance
            <span className="sub">dictation for the harness composer</span>
          </div>
          <label className="engine">
            Engine
            <select value={engineKind} onChange={(e) => setEngineKind(e.target.value as any)} disabled={dictation.listening}>
              <option value="parakeet">Parakeet Ultra (native, local server)</option>
              <option value="webspeech">Browser Web Speech API</option>
            </select>
          </label>
        </header>

        <ol className="thread">
          {messages.map((m) => (
            <li key={m.id} className={m.id === 0 ? 'msg hint' : 'msg'}>
              {m.text}
            </li>
          ))}
        </ol>

        <div className="composer">
          <textarea
            ref={ref}
            value={draft}
            onChange={(e) => setDraft(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter' && !e.shiftKey) {
                e.preventDefault();
                send();
              }
            }}
            placeholder="Message the agent…  (⌥ Space to talk)"
            rows={3}
            spellCheck={false}
          />
          <div className="tools">
            <span className="status">{statusText(dictation)}</span>
            <MicButton dictation={dictation} size={34} />
            <button className="send" onClick={send} disabled={!draft.trim()}>
              Send
            </button>
          </div>
        </div>
        <DictationOverlay dictation={dictation} />
      </main>

      <aside className="side">
        <section>
          <h2>Harness context</h2>
          <p className="note">What the harness knows: files, symbols, agents, commands. One per line; <code>term = spoken | forms</code> optional.</p>
          <textarea className="vocab" value={vocabSrc} onChange={(e) => setVocabSrc(e.target.value)} rows={10} spellCheck={false} />
        </section>

        <section>
          <h2>Simulate speech</h2>
          <p className="note">
            Runs the full pipeline without a mic. <code>word~0.3[alt|alt]</code> sets confidence and alternatives.
          </p>
          <div className="presets">
            {PRESETS.map((p) => (
              <button key={p.label} onMouseDown={(e) => e.preventDefault()} onClick={() => setSay(p.say)} className={say === p.say ? 'on' : ''}>
                {p.label}
              </button>
            ))}
          </div>
          <div className="say">
            <input value={say} onChange={(e) => setSay(e.target.value)} onKeyDown={(e) => e.key === 'Enter' && dictation.controller?.feedText(say)} />
            <button
              onMouseDown={(e) => e.preventDefault()}
              onClick={() => {
                ref.current?.focus();
                dictation.controller?.feedText(say);
              }}
            >
              Speak
            </button>
          </div>
          <div className="samples">
            <span>Real audio through the engine:</span>
            <button onMouseDown={(e) => e.preventDefault()} onClick={() => feedSample('a.wav')} disabled={engineKind === 'webspeech'}>
              sample A
            </button>
            <button onMouseDown={(e) => e.preventDefault()} onClick={() => feedSample('b.wav')} disabled={engineKind === 'webspeech'}>
              sample B
            </button>
          </div>
        </section>

        <section>
          <h2>Pipeline</h2>
          {log ? (
            <ol className="trace">
              {log.trace.map((s, i) => (
                <li key={i}>
                  <span className={`stage ${s.stage}`}>{s.stage}</span>
                  <span className="t">{s.text}</span>
                  {s.detail && <span className="d">{s.detail}</span>}
                </li>
              ))}
              <li>
                <span className="stage out">actions</span>
                <span className="t">{log.actions.join(' → ') || 'none'}</span>
                {log.timing && <span className="d">{log.timing}</span>}
              </li>
            </ol>
          ) : (
            <p className="note">Speak or simulate to see each stage.</p>
          )}
          <div className="legend">
            <span><i className="u" /> unsure</span>
            <span><i className="v" /> vocabulary</span>
            <span><i className="r" /> correction</span>
          </div>
        </section>
      </aside>
    </div>
  );
}

function statusText(d: ReturnType<typeof useDictation>) {
  switch (d.status) {
    case 'loading':
      return `Loading model ${d.progress !== undefined ? Math.round(d.progress * 100) + '%' : ''}`;
    case 'listening':
      return d.speaking ? 'Hearing you…' : 'Listening';
    case 'processing':
      return 'Transcribing…';
    case 'error':
      return d.error ?? 'Error';
    default:
      return d.spans.length ? `${d.spans.length} marked · hover to review` : '';
  }
}
