"""STT accuracy runner for vocaret-cli (stdlib only; uses bench/wer.py).

Every accuracy invocation uses the CLI defaults for VAD (built in; no --vad-model) and default
threads (no --threads). Standard cells run with --cleanup off so models are compared on what
they heard. The product model additionally runs the cells below it.

Standard cells (all models):
  en_bi            en set,     --lang en,de  --cleanup off
  de_bi            de set,     --lang en,de  --cleanup off
  en_pin           en set,     --lang en     --cleanup off
  de_pin           de set,     --lang de     --cleanup off
  switch_bi        switch set, --lang en,de  --cleanup off
  mixed_novocab    mixed set,  --lang en,de  --cleanup off
  mixed_vocab      mixed set,  --lang en,de  --cleanup off, each file's .vocab (one invocation per file)
Product-only cells:
  cleanon_en, cleanon_de, cleanon_switch, cleanon_mixed_vocab    default cleanup, --lang en,de
  en_large, de_large         the 300-utterance sets (bench/build_fleurs.py), language pinned,
                             --cleanup off: the cells to judge an engine change by
  en_pink20 ... de_clip12    degraded copies of 100 of those (bench/build_noisy.py)
  voice_en, voice_de         recorded real voices (bench/build_voice.py): default cleanup, each
                             file's vocabulary, the expected voice command checked

Every set result carries a 95% interval for its WER (files resampled) and, for references with
punctuation, F1 for sentence ends, commas and capitals. bench/compare.py compares two runs.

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
BUILD_CLI = ROOT + "/native/build/vocaret-cli.exe"
BIN_CLI = ROOT + "/bench/bin/vocaret-cli.exe"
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

# The 300-utterance sets, their degraded copies and the recorded voices (product model only).
NOISY_VARIANTS = ["pink20", "pink10", "babble10", "quiet30", "clip12", "noiseonly"]
for _lang in ("en", "de"):
    CELLS[f"{_lang}_large"] = (f"{_lang}-large", _lang, None, "off")
    PRODUCT_EXTRA.append(f"{_lang}_large")
for _variant in NOISY_VARIANTS:
    for _lang in ("en", "de"):
        CELLS[f"{_lang}_{_variant}"] = (f"{_lang}-large-{_variant}", _lang, None, "off")
        PRODUCT_EXTRA.append(f"{_lang}_{_variant}")
for _lang in ("en", "de"):
    CELLS[f"voice_{_lang}"] = (f"voice-{_lang}", _lang, "per-file", None)
    PRODUCT_EXTRA.append(f"voice_{_lang}")

# vocaret_event.command -> the name used in the voice set's .command files
COMMAND_NAMES = {1: "new_line", 2: "new_paragraph", 3: "undo", 4: "replace", 5: "delete",
                 6: "delete_last_word", 7: "delete_last_sentence", 8: "bullet_list",
                 9: "numbered_list", 10: "send", 11: "clear"}


def set_language(setname):
    """The one language of a set ("en", "en-large", "voice-de", ...), None for mixed-language sets."""
    for lang in ("en", "de"):
        if setname == lang or setname.startswith(lang + "-") or setname.endswith("-" + lang):
            return lang
    return None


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


def parse_commands(stdout):
    """file -> names of the voice commands its FINAL events reported, in order."""
    res = {}
    for line in stdout.splitlines():
        if line.startswith("{") and '"command":' in line:
            try:
                o = json.loads(line)
            except ValueError:
                continue
            if o.get("type") == "event" and o.get("kind") == "final" and o.get("command"):
                res.setdefault(o["file"], []).append(COMMAND_NAMES.get(o["command"], str(o["command"])))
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
        if not os.path.isdir(f"{DATA}/{setname}"):
            # An optional set that was not built on this machine (large, degraded, voices).
            print(f"skip: {cell} (no bench/data/{setname})", file=sys.stderr)
            return
        writer.write({"type": "set_result", "ts": now(), **base, "files_requested": 0, "error": "no files"})
        return
    print(f"accuracy: {model} {cell} ({len(files)} files)", file=sys.stderr)
    common = ["transcribe", "--model", mpath, "--lang", lang, "--no-partials", "--json"]
    if cleanup:
        common += ["--cleanup", cleanup]
    results = {}  # wav -> (summary or None, exit_code, cmdline, stderr_tail, wall)
    said = {}     # wav -> voice commands reported for it
    if vocab_mode == "per-file":
        for wav in files:
            vocab = wav[:-4] + ".vocab"
            has_vocab = os.path.exists(vocab) and read_text(vocab).strip()
            code, so, se, wall, cmdline = run_cli(cli, common + (["--vocab-file", vocab] if has_vocab else []) + [wav])
            writer.write({"type": "invocation", "ts": now(), **base, "file": os.path.basename(wav)[:-4],
                          "command": cmdline, "exit_code": code, "wall_s": wall, "stderr_tail": se[-1500:]})
            results[wav] = (parse_summaries(so).get(wav), code, cmdline, se[-1500:], wall)
            said.update(parse_commands(so))
    else:
        code, so, se, wall, cmdline = run_cli(cli, common + files)
        writer.write({"type": "invocation", "ts": now(), **base, "command": cmdline, "exit_code": code,
                      "wall_s": wall, "stderr_tail": se[-1500:]})
        sums = parse_summaries(so)
        said = parse_commands(so)
        for wav in files:
            results[wav] = (sums.get(wav), code, cmdline, se[-1500:], wall)

    agg = dict(files=0, empty=0, failed=0, invocation_failures=0, ref_words=0, errors=0, ref_chars=0,
               char_errors=0, audio_ms=0, decode_ms=0, lang_ok=0, lang_n=0, both_langs=0,
               exact_langs=0, lang_wrong=0, terms=0, term_hits=0, anomalies={},
               commands_expected=0, commands_right=0, commands_missed=0, commands_wrong=0, commands_false=0)
    punct = dict.fromkeys(wer.PUNCT_KEYS, 0)
    per_file = []  # (errors, ref_words) of every file, failed ones included: for the interval
    set_lang = set_language(setname)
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
            per_file.append((ref_words, ref_words))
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
        per_file.append((s["errors"], s["ref_words"]))
        pc = wer.punct_caps(ref, hyp)
        rec["punct"] = pc
        for k in wer.PUNCT_KEYS:
            punct[k] += pc[k]
        if not hyp.strip():
            agg["empty"] += 1
        expected = None
        if set_lang:
            expected = set_lang
            lang_ok = bool(got) and all(l == set_lang for l in got)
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
        if set_lang and hyp.strip() and not lang_ok:
            agg["lang_wrong"] += 1
        if os.path.exists(wav[:-4] + ".vocab"):
            terms = [t.strip() for t in read_text(wav[:-4] + ".vocab").splitlines() if t.strip()]
            hits, total = wer.term_hits(terms, hyp)
            rec["term_hits"], rec["term_total"] = hits, total
            agg["terms"] += total
            agg["term_hits"] += hits
        if os.path.exists(wav[:-4] + ".command"):
            # The voice command the speaker gave ("" = none): the engine has to report exactly it.
            want = read_text(wav[:-4] + ".command").strip()
            got_cmds = said.get(wav, [])
            rec["command_expected"], rec["commands"] = want, got_cmds
            if want:
                agg["commands_expected"] += 1
                if got_cmds == [want]:
                    agg["commands_right"] += 1
                elif not got_cmds:
                    agg["commands_missed"] += 1
                else:
                    agg["commands_wrong"] += 1
            elif got_cmds:
                agg["commands_false"] += 1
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
    ci = wer.bootstrap_wer(per_file)
    out["wer_ci95"] = list(ci) if ci else None
    out["files_with_text"] = agg["files"] - agg["empty"]  # for the noise-only sets: false utterances
    out["punct"] = punct
    out["sentence_end_f1"] = wer.f1(punct["end_tp"], punct["end_fp"], punct["end_fn"])
    out["comma_f1"] = wer.f1(punct["comma_tp"], punct["comma_fp"], punct["comma_fn"])
    out["mark_f1"] = wer.f1(punct["mark_tp"], punct["mark_fp"], punct["mark_fn"])
    out["capital_f1"] = wer.f1(punct["cap_tp"], punct["cap_fp"], punct["cap_fn"])
    if set_lang:
        out["lang_accuracy"] = agg["lang_ok"] / agg["lang_n"] if agg["lang_n"] else None
        out["wrong_language_files"] = agg["lang_wrong"]
    if setname == "switch":
        out["lang_accuracy"] = agg["exact_langs"] / agg["lang_n"] if agg["lang_n"] else None
        out["both_langs_files"] = agg["both_langs"]
    if agg["terms"]:
        out["term_hits"], out["terms"] = agg["term_hits"], agg["terms"]
        out["term_recall"] = agg["term_hits"] / agg["terms"]
    if agg["commands_expected"] or agg["commands_false"]:
        out["commands"] = {k[len("commands_"):]: agg[k] for k in agg if k.startswith("commands_")}
    writer.write(out)
    low, high = ci if ci else (None, None)
    print(f"  -> WER {out['wer']} [{low}, {high}] files {agg['files']}/{len(files)} failed {agg['failed']} "
          f"empty {agg['empty']}", file=sys.stderr)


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
