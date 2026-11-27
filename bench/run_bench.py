"""STT accuracy runner for parlance-cli (stdlib only; uses bench/wer.py).

Run 3 (product model + references). Every accuracy invocation uses the CLI defaults for VAD
(built in; no --vad-model) and default threads (no --threads). Standard cells run with
--cleanup off so models are compared on what they heard. The product model additionally runs
cleanup-on cells (default cleanup) on en, de, switch and mixed+vocab.

Standard cells (all models):
  en_bi            en set,     --lang en,de  --cleanup off
  de_bi            de set,     --lang en,de  --cleanup off
  en_pin           en set,     --lang en     --cleanup off
  de_pin           de set,     --lang de     --cleanup off
  switch_bi        switch set, --lang en,de  --cleanup off
  mixed_novocab    mixed set,  --lang en,de  --cleanup off
  mixed_vocab      mixed set,  --lang en,de  --cleanup off, each file's .vocab (one invocation per file)
Product-only cleanup-on cells (default cleanup), lang en,de:
  cleanon_en, cleanon_de, cleanon_switch, cleanon_mixed_vocab

Cells are resumable (--resume skips a model/cell that has a set_result record).
Output: bench/out/accuracy.jsonl.

Usage
  python bench/run_bench.py [--models a.bin,b.bin] [--cells c1,c2] [--limit N] [--resume] [--out FILE]
"""
import argparse, datetime, glob, json, os, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import wer  # noqa: E402

ROOT = os.path.dirname(HERE).replace("\\", "/")
BUILD_CLI = ROOT + "/native/build/parlance-cli.exe"
BIN_CLI = ROOT + "/bench/bin/parlance-cli.exe"
MODELS = ROOT + "/models"
DATA = ROOT + "/bench/data"
OUT = ROOT + "/bench/out"
TIMEOUT_S = 3600

PRODUCT = "ggml-parakeet-ultra-q6_k.bin"
# cheap first; product model after the other Parakeet; turbo (slow) last
MODEL_ORDER = [
    "ggml-small-q5_1.bin",
    "ggml-parakeet-tdt-0.6b-v3-q8_0.bin",
    "ggml-parakeet-ultra-q8_0.bin",
    PRODUCT,
    "ggml-large-v3-turbo-q8_0.bin",
]

# cell -> (set dir, --lang, vocabulary mode, cleanup)  cleanup: "off" or None (default)
CELLS = {
    "en_bi": ("en", "en,de", None, "off"),
    "de_bi": ("de", "en,de", None, "off"),
    "en_pin": ("en", "en", None, "off"),
    "de_pin": ("de", "de", None, "off"),
    "switch_bi": ("switch", "en,de", None, "off"),
    "mixed_novocab": ("mixed", "en,de", None, "off"),
    "mixed_vocab": ("mixed", "en,de", "per-file", "off"),
    "cleanon_en": ("en", "en,de", None, None),
    "cleanon_de": ("de", "en,de", None, None),
    "cleanon_switch": ("switch", "en,de", None, None),
    "cleanon_mixed_vocab": ("mixed", "en,de", "per-file", None),
}
STANDARD_CELLS = ["en_bi", "de_bi", "en_pin", "de_pin", "switch_bi", "mixed_novocab", "mixed_vocab"]
PRODUCT_EXTRA = ["cleanon_en", "cleanon_de", "cleanon_switch", "cleanon_mixed_vocab"]


def now():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def copy_cli():
    os.makedirs(os.path.dirname(BIN_CLI), exist_ok=True)
    if os.path.exists(BUILD_CLI):
        try:
            shutil.copy2(BUILD_CLI, BIN_CLI)
        except OSError as e:
            print(f"warning: could not copy CLI ({e}); using existing bench/bin copy", file=sys.stderr)
    if not os.path.exists(BIN_CLI):
        sys.exit(f"no CLI found at {BUILD_CLI} or {BIN_CLI}")
    return BIN_CLI


def run_cli(cli, args, env=None):
    """Run the CLI with list args (no shell). Returns (exit_code, stdout, stderr, wall_s, cmdline)."""
    cmd = [cli] + args
    t0 = time.time()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace",
                           timeout=TIMEOUT_S, env=env)
        code, so, se = p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as e:
        code = -9
        so = e.stdout.decode("utf-8", "replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        se = ((e.stderr.decode("utf-8", "replace") if isinstance(e.stderr, bytes) else (e.stderr or "")) + "\nTIMEOUT")
    return code, so, se, round(time.time() - t0, 2), subprocess.list2cmdline(cmd)


def parse_summaries(stdout):
    res = {}
    for line in stdout.splitlines():
        if line.startswith("{"):
            try:
                o = json.loads(line)
            except ValueError:
                continue
            if o.get("type") == "summary":
                res[o["file"]] = o
    return res


class Writer:
    def __init__(self, path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        self.f = open(path, "a", encoding="utf-8", newline="\n")

    def write(self, rec):
        self.f.write(json.dumps(rec, ensure_ascii=False) + "\n")
        self.f.flush()


def load_done(path):
    done = set()
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                try:
                    o = json.loads(line)
                except ValueError:
                    continue
                if o.get("type") == "set_result":
                    done.add((o["model"], o["variant"]))
    return done


def read_text(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def set_files(setname, limit):
    files = [f.replace("\\", "/") for f in sorted(glob.glob(f"{DATA}/{setname}/*.wav"))]
    return files[:limit] if limit else files


def anomalies(hyp, ref_words, lang_ok, expected_lang):
    flags = []
    words = hyp.split()
    if not hyp.strip():
        flags.append("empty")
    if ref_words and len(words) > 2 * ref_words + 5:
        flags.append("too_long")
    if len(words) >= 8:
        counts = {}
        for i in range(len(words) - 2):
            g = tuple(w.lower() for w in words[i:i + 3])
            counts[g] = counts.get(g, 0) + 1
        if max(counts.values()) >= 4:
            flags.append("looping")
    if expected_lang and hyp.strip() and not lang_ok:
        flags.append("wrong_language")
    return flags


def accuracy_cell(cli, model, cell, limit, writer):
    setname, lang, vocab_mode, cleanup = CELLS[cell]
    mpath = MODELS + "/" + model
    files = set_files(setname, limit)
    base = {"pass": "accuracy", "model": model, "variant": cell, "set": setname, "lang": lang,
            "cleanup": cleanup or "default"}
    if not files:
        writer.write({"type": "set_result", "ts": now(), **base, "files_requested": 0, "error": "no files"})
        return
    print(f"accuracy: {model} {cell} ({len(files)} files)", file=sys.stderr)
    common = ["transcribe", "--model", mpath, "--lang", lang, "--no-partials", "--json"]
    if cleanup:
        common += ["--cleanup", cleanup]
    results = {}  # wav -> (summary or None, exit_code, cmdline, stderr_tail, wall)
    if vocab_mode == "per-file":
        for wav in files:
            code, so, se, wall, cmdline = run_cli(cli, common + ["--vocab-file", wav[:-4] + ".vocab", wav])
            writer.write({"type": "invocation", "ts": now(), **base, "file": os.path.basename(wav)[:-4],
                          "command": cmdline, "exit_code": code, "wall_s": wall, "stderr_tail": se[-1500:]})
            results[wav] = (parse_summaries(so).get(wav), code, cmdline, se[-1500:], wall)
    else:
        code, so, se, wall, cmdline = run_cli(cli, common + files)
        writer.write({"type": "invocation", "ts": now(), **base, "command": cmdline, "exit_code": code,
                      "wall_s": wall, "stderr_tail": se[-1500:]})
        sums = parse_summaries(so)
        for wav in files:
            results[wav] = (sums.get(wav), code, cmdline, se[-1500:], wall)

    agg = dict(files=0, empty=0, failed=0, invocation_failures=0, ref_words=0, errors=0, ref_chars=0,
               char_errors=0, audio_ms=0, decode_ms=0, lang_ok=0, lang_n=0, both_langs=0,
               exact_langs=0, lang_wrong=0, terms=0, term_hits=0, anomalies={})
    failures = []
    for wav in files:
        name = os.path.basename(wav)[:-4]
        summ, code, cmdline, se_tail, wall = results[wav]
        ref = read_text(wav[:-4] + ".txt").strip()
        ref_norm = wer.normalize(ref)
        ref_words = len(ref_norm.split())
        ref_chars = len("".join(ref_norm.split()))
        agg["ref_words"] += ref_words
        agg["ref_chars"] += ref_chars
        if summ is None:
            agg["failed"] += 1
            agg["errors"] += ref_words          # a missing file counts as all words deleted
            agg["char_errors"] += ref_chars
            failures.append({"file": name, "exit_code": code, "stderr_tail": se_tail[-600:]})
            writer.write({"type": "file_error", "ts": now(), **base, "file": name, "command": cmdline,
                          "exit_code": code, "stderr_tail": se_tail[-1500:]})
            continue
        if code != 0:
            agg["invocation_failures"] += 1
        hyp = summ.get("text", "")
        s = wer.score(ref, hyp)
        got = summ.get("languages") or []
        rec = {"type": "file_result", "ts": now(), **base, "file": name, "ref": ref, "hyp": hyp,
               "wer": s["wer"], "cer": s["cer"], "ref_words": s["ref_words"], "errors": s["errors"],
               "sub": s["sub"], "del": s["del"], "ins": s["ins"], "ref_chars": s["ref_chars"],
               "char_errors": s["char_errors"], "languages": got, "audio_ms": summ.get("audio_ms"),
               "decode_ms_total": summ.get("decode_ms_total"), "n_utterances": summ.get("n_utterances"),
               "n_errors": summ.get("n_errors"), "backend": summ.get("backend"),
               "model_type": summ.get("model_type"), "command": cmdline, "exit_code": code, "wall_s": wall}
        agg["files"] += 1
        agg["errors"] += s["errors"]
        agg["char_errors"] += s["char_errors"]
        agg["audio_ms"] += summ.get("audio_ms") or 0
        agg["decode_ms"] += summ.get("decode_ms_total") or 0
        if not hyp.strip():
            agg["empty"] += 1
        expected = None
        if setname in ("en", "de"):
            expected = setname
            lang_ok = bool(got) and all(l == setname for l in got)
            agg["lang_n"] += 1
            agg["lang_ok"] += int(lang_ok)
        elif setname == "switch":
            exp = read_text(wav[:-4] + ".langs").strip().split(",")
            rec["expected_langs"] = exp
            rec["langs_exact"] = got == exp
            rec["both_langs"] = {"en", "de"} <= set(got)
            lang_ok = rec["langs_exact"]
            agg["exact_langs"] += int(rec["langs_exact"])
            agg["both_langs"] += int(rec["both_langs"])
            agg["lang_n"] += 1
        else:
            lang_ok = True
        if setname in ("en", "de") and hyp.strip() and not lang_ok:
            agg["lang_wrong"] += 1
        if setname == "mixed":
            terms = [t.strip() for t in read_text(wav[:-4] + ".vocab").splitlines() if t.strip()]
            hits, total = wer.term_hits(terms, hyp)
            rec["term_hits"], rec["term_total"] = hits, total
            agg["terms"] += total
            agg["term_hits"] += hits
        rec["flags"] = anomalies(hyp, s["ref_words"], lang_ok, expected)
        for f in rec["flags"]:
            agg["anomalies"][f] = agg["anomalies"].get(f, 0) + 1
        writer.write(rec)

    out = {"type": "set_result", "ts": now(), **base, "files_requested": len(files), "files": agg["files"],
           "failed_files": agg["failed"], "invocation_failures": agg["invocation_failures"],
           "empty_outputs": agg["empty"], "ref_words": agg["ref_words"], "errors": agg["errors"],
           "wer": agg["errors"] / agg["ref_words"] if agg["ref_words"] else None,
           "cer": agg["char_errors"] / agg["ref_chars"] if agg["ref_chars"] else None,
           "audio_min": round(agg["audio_ms"] / 60000, 3),
           "anomaly_counts": agg["anomalies"], "failures": failures[:8]}
    if setname in ("en", "de"):
        out["lang_accuracy"] = agg["lang_ok"] / agg["lang_n"] if agg["lang_n"] else None
        out["wrong_language_files"] = agg["lang_wrong"]
    if setname == "switch":
        out["lang_accuracy"] = agg["exact_langs"] / agg["lang_n"] if agg["lang_n"] else None
        out["both_langs_files"] = agg["both_langs"]
    if setname == "mixed":
        out["term_hits"], out["terms"] = agg["term_hits"], agg["terms"]
        out["term_recall"] = agg["term_hits"] / agg["terms"] if agg["terms"] else None
    writer.write(out)
    print(f"  -> WER {out['wer']} files {agg['files']}/{len(files)} failed {agg['failed']} empty {agg['empty']}",
          file=sys.stderr)


def accuracy_pass(cli, models, cells_filter, limit, done, writer):
    for m in models:
        cells = STANDARD_CELLS + (PRODUCT_EXTRA if m == PRODUCT else [])
        if cells_filter:
            cells = [c for c in cells if c in cells_filter]
        for cell in cells:
            if (m, cell) in done:
                print(f"skip (resume): {m} {cell}", file=sys.stderr)
                continue
            accuracy_cell(cli, m, cell, limit, writer)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--models", help="comma-separated file names in models/ (default: the 5 models, in run order)")
    ap.add_argument("--cells", default="", help="comma-separated cell names (default: all applicable)")
    ap.add_argument("--limit", type=int, default=0, help="first N files per set (smoke tests)")
    ap.add_argument("--resume", action="store_true")
    ap.add_argument("--out", default=None)
    a = ap.parse_args()

    cli = copy_cli()
    models = a.models.split(",") if a.models else MODEL_ORDER
    out = a.out or f"{OUT}/accuracy.jsonl"
    done = load_done(out) if a.resume else set()
    writer = Writer(out)

    code, so, se, wall, cmdline = run_cli(cli, ["info"])
    writer.write({"type": "run_info", "ts": now(), "pass": "accuracy", "cli": cli, "cli_source": BUILD_CLI,
                  "info": so.strip(), "info_command": cmdline, "info_exit_code": code,
                  "models": models, "vad": "built-in (--vad auto default, no --vad-model)",
                  "threads": "default (no --threads flag)", "limit": a.limit, "resume": a.resume,
                  "note": "timings are under load; not speed numbers"})
    cells = [c.strip() for c in a.cells.split(",") if c.strip()]
    accuracy_pass(cli, models, cells, a.limit, done, writer)
    writer.write({"type": "run_done", "ts": now(), "pass": "accuracy"})
    print(f"done -> {out}", file=sys.stderr)


if __name__ == "__main__":
    main()
