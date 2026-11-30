"""Record the sentences of bench/voice/prompts.txt with a browser and a microphone (stdlib only).

  python bench/record.py [--port 5190]

then open http://localhost:5190 in a browser on the same computer. The page shows one sentence
at a time; each recording is saved as bench/data/voice-raw/<speaker>/<id>.wav (16 kHz mono).
bench/build_voice.py turns those folders into the test sets, bench/run_bench.py scores them.

The server listens on localhost only and writes nothing outside bench/data/voice-raw.
"""
import argparse, json, os, re, sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
RAW = os.path.join(HERE, "data", "voice-raw")
PROMPTS = os.path.join(HERE, "voice", "prompts.txt")
PAGE = os.path.join(HERE, "record.html")
MAX_BYTES = 20 << 20
NAME = re.compile(r"[a-z0-9]+(-[a-z0-9]+)*")
PROMPT_ID = re.compile(r"(en|de)-[a-z]\d\d")


def read_prompts():
    """[{id, lang, kind, say}] from prompts.txt (the same format bench/build_voice.py reads)."""
    out = []
    with open(PROMPTS, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = [p.strip() for p in line.split("::")]
            head = parts[0].split()
            if len(head) == 2 and len(parts) >= 2 and PROMPT_ID.fullmatch(head[0]):
                out.append({"id": head[0], "lang": head[0][:2], "kind": head[1], "say": parts[1]})
    return out


class Handler(BaseHTTPRequestHandler):
    def reply(self, code, body, ctype="text/plain; charset=utf-8"):
        data = body if isinstance(body, bytes) else body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        url = urlparse(self.path)
        q = parse_qs(url.query)
        if url.path == "/":
            with open(PAGE, "rb") as f:
                return self.reply(200, f.read(), "text/html; charset=utf-8")
        if url.path == "/prompts":
            lang = q.get("lang", ["en"])[0]
            speaker = q.get("speaker", [""])[0]
            prompts = [p for p in read_prompts() if p["lang"] == lang]
            done = []
            if NAME.fullmatch(speaker) and os.path.isdir(os.path.join(RAW, speaker)):
                have = {n[:-4] for n in os.listdir(os.path.join(RAW, speaker)) if n.endswith(".wav")}
                done = [p["id"] for p in prompts if p["id"] in have]
            return self.reply(200, json.dumps({"prompts": prompts, "done": done}), "application/json")
        self.reply(404, "not found")

    def do_POST(self):
        url = urlparse(self.path)
        q = parse_qs(url.query)
        if url.path != "/save":
            return self.reply(404, "not found")
        speaker, pid = q.get("speaker", [""])[0], q.get("id", [""])[0]
        if not NAME.fullmatch(speaker) or len(speaker) > 32 or not PROMPT_ID.fullmatch(pid):
            return self.reply(400, "bad speaker or sentence id")
        if pid not in {p["id"] for p in read_prompts()}:
            return self.reply(400, "no such sentence")
        try:
            size = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            size = 0
        if size < 44 or size > MAX_BYTES:
            return self.reply(400, "recording is empty or too large")
        data = self.rfile.read(size)
        if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
            return self.reply(400, "not a WAV file")
        folder = os.path.join(RAW, speaker)
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, pid + ".wav")
        with open(path + ".part", "wb") as f:
            f.write(data)
        os.replace(path + ".part", path)
        self.reply(200, "saved")

    def log_message(self, fmt, *args):
        if "/save" in (args[0] if args else ""):
            sys.stderr.write("%s\n" % (fmt % args))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=5190)
    a = ap.parse_args()
    server = ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    print(f"Open http://localhost:{a.port} in a browser. Recordings go to {RAW}. Ctrl+C stops.")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
