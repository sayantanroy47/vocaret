// Dev-server bridge between the page and the native engine.
//
// One `parlance-cli stream` process holds one live session (see the stream
// command in native/tools/parlance-cli/main.cpp). The page:
//   GET  /api/events    server-sent events: every JSON line the CLI prints
//   POST /api/audio     raw int16 LE mono 16 kHz PCM, about 100 ms per request
//   POST /api/context   {"context": "draft before caret", "vocab": ["Redis", ...]}
//   POST /api/control   {"cmd": "finish" | "flush" | "reset" | "cancel"}
//   POST /api/settings  {"cleanup": "fillers,repeats,...", "lang": "en"} (restarts the engine)
//   GET  /api/info      paths and current settings
//   GET  /samples/*.wav native/tests/samples
//
// Env: PARLANCE_CLI, PARLANCE_MODEL override the paths below.
import { spawn, type ChildProcessWithoutNullStreams } from 'node:child_process';
import { chmodSync, copyFileSync, createReadStream, existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import type { IncomingMessage, ServerResponse } from 'node:http';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import type { Plugin } from 'vite';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '../..');
const exe = process.platform === 'win32' ? 'parlance-cli.exe' : 'parlance-cli';
const CLI = process.env.PARLANCE_CLI ?? join(root, 'native/build', exe);
const MODEL = process.env.PARLANCE_MODEL ?? join(root, 'models/ggml-parakeet-ultra-q6_k.bin');
const SAMPLES = join(root, 'native/tests/samples');

export interface EngineSettings {
  /** `--cleanup` value: "default", "off" or a comma list. */
  cleanup: string;
  /** `--lang` allow-list, e.g. "en" or "en,de". */
  lang: string;
}

export function enginePlugin(): Plugin {
  let proc: ChildProcessWithoutNullStreams | null = null;
  let starts = 0;
  let pending = '';
  let ready: string | null = null;
  let settings: EngineSettings = { cleanup: 'default', lang: 'en' };
  const clients = new Set<ServerResponse>();

  const broadcast = (line: string) => {
    for (const c of clients) c.write(`data: ${line}\n\n`);
  };

  const frame = (type: string, payload: Buffer = Buffer.alloc(0)) => {
    if (!proc || proc.stdin.destroyed) return;
    const head = Buffer.alloc(5);
    head.write(type, 0, 'latin1');
    head.writeUInt32LE(payload.length, 1);
    proc.stdin.write(Buffer.concat([head, payload]));
  };

  const stop = () => {
    const p = proc;
    proc = null;
    ready = null;
    if (!p) return;
    try {
      const q = Buffer.from([0x51, 0, 0, 0, 0]); // 'Q'
      p.stdin.end(q);
    } catch {}
    setTimeout(() => p.exitCode === null && p.kill(), 2000);
  };

  const start = () => {
    stop();
    if (!existsSync(CLI) || !existsSync(MODEL)) {
      const missing = !existsSync(CLI) ? `engine CLI not found at ${CLI} (build native/ first)` : `model not found at ${MODEL}`;
      broadcast(JSON.stringify({ type: 'fatal', message: missing }));
      console.error(`[parlance] ${missing}`);
      return;
    }
    const args = ['stream', '--model', MODEL, '--words', '--lang', settings.lang, '--cleanup', settings.cleanup];
    // Run a copy: Windows locks a running .exe, which would block rebuilding native/.
    let exePath = CLI;
    try {
      exePath = join(tmpdir(), `parlance-cli-demo-${process.pid}-${++starts}${process.platform === 'win32' ? '.exe' : ''}`);
      copyFileSync(CLI, exePath);
      if (process.platform !== 'win32') chmodSync(exePath, 0o755);
    } catch {
      exePath = CLI; // the previous copy is still running: use the original
    }
    const p = spawn(exePath, args, { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
    proc = p;
    pending = '';
    console.log(`[parlance] ${CLI} ${args.join(' ')}`);
    p.stdout.setEncoding('utf8');
    p.stdout.on('data', (chunk: string) => {
      pending += chunk;
      let i: number;
      while ((i = pending.indexOf('\n')) >= 0) {
        const line = pending.slice(0, i).trim();
        pending = pending.slice(i + 1);
        if (!line) continue;
        if (line.startsWith('{"type":"ready"')) ready = line;
        if (line.includes('"kind":"final"')) logFinal(line);
        broadcast(line);
      }
    });
    p.stderr.setEncoding('utf8');
    p.stderr.on('data', (d: string) => {
      for (const l of d.split(/\r?\n/).filter(Boolean)) {
        console.log(`[engine] ${l}`);
        broadcast(JSON.stringify({ type: 'log', text: l }));
      }
    });
    p.on('exit', (code) => {
      if (proc === p) {
        proc = null;
        ready = null;
        broadcast(JSON.stringify({ type: 'exit', code }));
      }
    });
  };

  const logFinal = (line: string) => {
    try {
      const e = JSON.parse(line);
      if (e.text) console.log(`[final] join ${e.join}: ${e.text}${e.verbatim_text ? `   (heard: ${e.verbatim_text})` : ''}`);
    } catch {}
  };

  const body = (req: IncomingMessage) =>
    new Promise<Buffer>((ok, fail) => {
      const parts: Buffer[] = [];
      req.on('data', (d: Buffer) => parts.push(d));
      req.on('end', () => ok(Buffer.concat(parts)));
      req.on('error', fail);
    });

  return {
    name: 'parlance-engine',
    configureServer(server) {
      start();
      server.httpServer?.on('close', stop);
      process.once('exit', stop);
      server.middlewares.use(async (req, res, next) => {
        const url = (req.url ?? '').split('?')[0];
        try {
          if (url === '/api/events' && req.method === 'GET') {
            res.writeHead(200, { 'Content-Type': 'text/event-stream', 'Cache-Control': 'no-cache', Connection: 'keep-alive' });
            res.write(': connected\n\n');
            clients.add(res);
            if (ready) res.write(`data: ${ready}\n\n`);
            req.on('close', () => clients.delete(res));
            return;
          }
          if (url === '/api/audio' && req.method === 'POST') {
            frame('A', await body(req));
            res.writeHead(204).end();
            return;
          }
          if (url === '/api/context' && req.method === 'POST') {
            const { context = '', vocab = [] } = JSON.parse(String(await body(req)) || '{}');
            const terms = (vocab as unknown[]).map(String).map((t) => t.replace(/[\r\n]+/g, ' ').trim()).filter(Boolean);
            frame('X', Buffer.concat([Buffer.from(String(context).slice(-400)), Buffer.from([0]), Buffer.from(terms.join('\n'))]));
            res.writeHead(204).end();
            return;
          }
          if (url === '/api/control' && req.method === 'POST') {
            const { cmd } = JSON.parse(String(await body(req)) || '{}');
            const t = ({ finish: 'F', flush: 'U', reset: 'R', cancel: 'C' } as Record<string, string>)[cmd];
            if (!t) throw new Error(`unknown cmd ${cmd}`);
            frame(t);
            res.writeHead(204).end();
            return;
          }
          if (url === '/api/settings' && req.method === 'POST') {
            const next = JSON.parse(String(await body(req)) || '{}');
            settings = {
              cleanup: /^[a-z,]+$/.test(next.cleanup ?? '') ? next.cleanup : settings.cleanup,
              lang: /^[a-z]{2}(,[a-z]{2})*$/.test(next.lang ?? '') ? next.lang : settings.lang,
            };
            start();
            res.writeHead(204).end();
            return;
          }
          if (url === '/api/info' && req.method === 'GET') {
            res.writeHead(200, { 'Content-Type': 'application/json' });
            res.end(JSON.stringify({ cli: CLI, model: MODEL, settings, running: !!proc }));
            return;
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
