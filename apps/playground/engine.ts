// Dev-server bridge between the page and the native engine.
//
// The engine runs through @vocaret/node (one `vocaret-cli stream` process,
// one live session). The page talks to it over HTTP:
//
//   GET  /api/events    server-sent events: status, engine events, levels, log lines, download progress
//   POST /api/audio     raw int16 LE mono 16 kHz PCM, about 100 ms per request
//   POST /api/context   {"context": "draft before caret", "vocab": ["Redis", ...]}
//   POST /api/control   {"cmd": "finish" | "flush" | "reset" | "cancel"}
//   POST /api/settings  {"cleanup": [...], "languages": [...], "pushToTalk": false, "model": "file.bin"} (restarts the engine)
//   POST /api/setup     download what is missing (the engine, a Parakeet model), then start
//   GET  /samples/*.wav native/tests/samples
//
// A host application does the same with its own transport: Electron IPC
// instead of HTTP, for example. Where the binary and the models come from is
// in scripts/paths.mjs (VOCARET_CLI and VOCARET_MODEL override it).
import { copyFileSync, createReadStream, existsSync, rmSync } from 'node:fs';
import type { IncomingMessage, ServerResponse } from 'node:http';
import { tmpdir } from 'node:os';
import { basename, join, sep } from 'node:path';
// By path, not by package name: the dev server then needs no build of the package.
import { Engine, install, PARAKEET_TDT_V3, type CleanupRule, type ReadyInfo } from '../../packages/node/src/index.ts';
import type { Plugin } from 'vite';
import { findCli, findModel, listModels, localDir, root } from '../../scripts/paths.mjs';

const SAMPLES = join(root, 'native/tests/samples');
const RULES: CleanupRule[] = ['fillers', 'repeats', 'hygiene', 'self', 'symbols', 'commands', 'punct', 'numbers'];

export interface Settings {
  cleanup: CleanupRule[];
  languages: string[];
  pushToTalk: boolean;
  /** File name of the model to run; null = the best Parakeet file found. */
  model: string | null;
}

/** A model file the playground can run. Parakeet files come first. */
export interface ModelChoice {
  name: string;
  bytes: number;
  parakeet: boolean;
}

/** The engine's state, replayed to every page that connects. */
export type Status =
  | { type: 'status'; state: 'starting' }
  | { type: 'status'; state: 'ready'; info: ReadyInfo; model: string; models: ModelChoice[]; settings: Settings }
  | { type: 'status'; state: 'missing'; message: string; fix: string; download: string }
  | { type: 'status'; state: 'downloading'; item: 'engine' | 'model'; file: string; received: number; total: number }
  | { type: 'status'; state: 'stopped'; message: string };

export function enginePlugin(): Plugin {
  let engine: Engine | null = null;
  let copy: string | null = null;
  let downloading = false;
  let status: Status = { type: 'status', state: 'starting' };
  let settings: Settings = {
    cleanup: ['fillers', 'repeats', 'hygiene', 'self', 'symbols', 'commands'],
    languages: ['en'],
    pushToTalk: false,
    model: null,
  };
  const clients = new Set<ServerResponse>();

  const broadcast = (msg: object) => {
    const line = `data: ${JSON.stringify(msg)}\n\n`;
    for (const c of clients) c.write(line);
  };
  const setStatus = (s: Status) => {
    status = s;
    broadcast(s);
    if (s.state === 'missing') console.error(`[vocaret] ${s.message}\n          ${s.fix}`);
    if (s.state === 'stopped') console.error(`[vocaret] ${s.message}`);
  };

  // A local build is run from a copy: Windows locks a running .exe, which
  // would block rebuilding native/ while the playground is open. A downloaded
  // release is run in place (its engine libraries sit next to it).
  const runnable = (cli: string) => {
    if (!cli.startsWith(join(root, 'native') + sep)) return cli;
    try {
      copy = join(tmpdir(), `vocaret-playground-${process.pid}-${Date.now()}-${basename(cli)}`);
      copyFileSync(cli, copy);
      return copy;
    } catch {
      copy = null;
      return cli;
    }
  };
  const removeCopy = (path: string | null) => {
    if (path) rmSync(path, { force: true });
  };

  const stop = async () => {
    const e = engine;
    const c = copy;
    engine = null;
    copy = null;
    if (e) await e.stop();
    removeCopy(c);
  };

  const start = async () => {
    await stop();
    if (downloading) return;
    setStatus({ type: 'status', state: 'starting' });
    const cli = findCli();
    const models = listModels();
    // The chosen file, or else Parakeet: the model the engine is built around.
    const model = models.find((m) => m.name === settings.model)?.path ?? findModel();
    if (!cli || !model) {
      const mb = Math.round(PARAKEET_TDT_V3.bytes / 1e6);
      setStatus({
        type: 'status',
        state: 'missing',
        message: !cli
          ? 'The engine binary (vocaret-cli) was not found.'
          : process.env.VOCARET_MODEL
            ? `VOCARET_MODEL points at ${process.env.VOCARET_MODEL}, which does not exist.`
            : 'No Parakeet model was found in models/.',
        fix: 'Download it here, or run `npm run setup` in the repository and press Try again.',
        download: process.env.VOCARET_MODEL
          ? ''
          : [!cli && 'the engine (5 MB)', !model && `Parakeet TDT 0.6B v3 (${mb} MB)`].filter(Boolean).join(' and '),
      });
      return;
    }
    const e = new Engine({
      cli: runnable(cli),
      model,
      cleanup: settings.cleanup.length ? settings.cleanup : 'off',
      languages: settings.languages,
      pushToTalk: settings.pushToTalk,
    });
    engine = e;
    let lastLog = '';
    // Every handler checks that its engine is still the current one: lines
    // from a process that is being replaced must not reach the page.
    e.on('event', (ev) => {
      if (engine !== e) return;
      if (ev.kind === 'final' && ev.text) console.log(`[final] ${ev.text}`);
      broadcast({ type: 'event', ...ev });
    });
    e.on('level', (l) => engine === e && broadcast({ type: 'level', ...l }));
    e.on('rejected', (r) => engine === e && broadcast({ type: 'rejected', ...r }));
    e.on('log', (text) => {
      lastLog = text;
      console.log(`[engine] ${text}`);
      if (engine === e) broadcast({ type: 'log', text });
    });
    e.on('exit', (code) => {
      if (engine !== e) return;
      engine = null;
      removeCopy(copy);
      copy = null;
      setStatus({ type: 'status', state: 'stopped', message: `The engine stopped (exit ${code}).${lastLog ? ` Last line: ${lastLog}` : ''}` });
    });
    try {
      const info = await e.start();
      if (engine !== e) return;
      console.log(`[vocaret] ${info.backend} ${info.modelType}, loaded in ${info.modelLoadMs} ms: ${model}`);
      setStatus({
        type: 'status',
        state: 'ready',
        info,
        model: basename(model),
        models: models.map(({ name, bytes, parakeet }) => ({ name, bytes, parakeet })),
        settings,
      });
    } catch (err) {
      if (engine !== e) return;
      engine = null;
      setStatus({ type: 'status', state: 'stopped', message: (err as Error).message });
    }
  };

  /** What `npm run setup` does, from the page: the same `install()` an application calls. */
  const setup = async () => {
    if (downloading) return;
    downloading = true;
    try {
      await stop();
      const cli = findCli();
      const wantModel = !findModel() && !process.env.VOCARET_MODEL;
      await install({
        dir: localDir,
        version: 'latest', // the version in this checkout may not be released yet
        engine: !cli,
        model: wantModel ? PARAKEET_TDT_V3 : false,
        onProgress: (p) => setStatus({ type: 'status', state: 'downloading', ...p }),
      });
    } catch (err) {
      downloading = false;
      setStatus({ type: 'status', state: 'stopped', message: `Download failed: ${(err as Error).message}` });
      return;
    }
    downloading = false;
    await start();
  };

  const body = (req: IncomingMessage) =>
    new Promise<Buffer>((ok, fail) => {
      const parts: Buffer[] = [];
      req.on('data', (d: Buffer) => parts.push(d));
      req.on('end', () => ok(Buffer.concat(parts)));
      req.on('error', fail);
    });
  const json = async (req: IncomingMessage) => JSON.parse(String(await body(req)) || '{}');

  return {
    name: 'vocaret-engine',
    configureServer(server) {
      void start();
      server.httpServer?.on('close', () => void stop());
      process.once('exit', () => removeCopy(copy));
      server.middlewares.use(async (req, res, next) => {
        const url = (req.url ?? '').split('?')[0];
        const done = () => void res.writeHead(204).end();
        try {
          if (url === '/api/events' && req.method === 'GET') {
            res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive' });
            res.write(`data: ${JSON.stringify(status)}\n\n`);
            clients.add(res);
            req.on('close', () => clients.delete(res));
            return;
          }
          if (req.method !== 'POST' && !url.startsWith('/samples/')) return next();
          if (url === '/api/audio') {
            engine?.pushAudio(await body(req));
            return done();
          }
          if (url === '/api/context') {
            const { context = '', vocab = [] } = await json(req);
            engine?.setContext({ precedingText: String(context), vocabulary: (vocab as unknown[]).map(String) });
            return done();
          }
          if (url === '/api/control') {
            const { cmd } = await json(req);
            if (cmd !== 'finish' && cmd !== 'flush' && cmd !== 'reset' && cmd !== 'cancel') throw new Error(`unknown cmd ${cmd}`);
            engine?.[cmd as 'finish']();
            return done();
          }
          if (url === '/api/settings') {
            const next = await json(req);
            settings = {
              cleanup: Array.isArray(next.cleanup) ? RULES.filter((r) => next.cleanup.includes(r)) : settings.cleanup,
              languages:
                Array.isArray(next.languages) && next.languages.length && next.languages.every((l: unknown) => /^[a-z]{2}$/.test(String(l)))
                  ? next.languages
                  : settings.languages,
              pushToTalk: typeof next.pushToTalk === 'boolean' ? next.pushToTalk : settings.pushToTalk,
              // Only a file that is in the list: the name never becomes a path.
              model: typeof next.model === 'string' && listModels().some((m) => m.name === next.model) ? next.model : settings.model,
            };
            void start();
            return done();
          }
          if (url === '/api/setup') {
            void setup();
            return done();
          }
          const m = /^\/samples\/([\w-]+\.wav)$/.exec(url);
          if (m && req.method === 'GET') {
            const f = join(SAMPLES, m[1]);
            if (!existsSync(f)) return next();
            res.writeHead(200, { 'Content-Type': 'audio/wav' });
            createReadStream(f).pipe(res);
            return;
          }
        } catch (e) {
          res.writeHead(400, { 'Content-Type': 'text/plain' }).end(String((e as Error).message));
          return;
        }
        next();
      });
    },
  };
}
