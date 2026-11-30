"""Build bench/out/report.md from bench/out/accuracy.jsonl, speed.jsonl, batch.jsonl, memory.jsonl.

Every number comes from a record in one of those files (latest record per key). Failed or empty
files are counted and marked with a dagger; WER counts a failed file's reference words as errors.

Usage: python bench/report.py [--out bench/out/report.md]
"""
import argparse, json, os, re

HERE = os.path.dirname(os.path.abspath(__file__))
OUT_DIR = os.path.join(HERE, "out")
CANDS = os.path.join(HERE, "..", "models", "candidates.json")

PRODUCT = "ggml-parakeet-ultra-q6_k.bin"
MODEL_ORDER = [
    "ggml-small-q5_1.bin",
    "ggml-parakeet-tdt-0.6b-v3-q8_0.bin",
    "ggml-parakeet-ultra-q8_0.bin",
    PRODUCT,
    "ggml-large-v3-turbo-q8_0.bin",
]
FAMILY = {
    "ggml-small-q5_1.bin": "Whisper (reference)",
    "ggml-parakeet-tdt-0.6b-v3-q8_0.bin": "Parakeet v3 (previous)",
    "ggml-parakeet-ultra-q8_0.bin": "Parakeet Ultra",
    PRODUCT: "Parakeet Ultra (product)",
    "ggml-large-v3-turbo-q8_0.bin": "Whisper (reference, slow)",
}
CELL_ORDER = ["en_bi", "de_bi", "en_pin", "de_pin", "switch_bi", "mixed_novocab", "mixed_vocab",
              "cleanon_en", "cleanon_de", "cleanon_switch", "cleanon_mixed_vocab"]


def pct(x, nd=1):
    return "-" if x is None else f"{100 * x:.{nd}f}%"


def num(x, nd=0):
    return "-" if x is None else f"{x:.{nd}f}"


def load(path):
    out = []
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            for line in f:
                try:
                    out.append(json.loads(line))
                except ValueError:
                    pass
    return out


def words(s):
    return re.sub(r"[^\w]+", " ", s.lower()).split()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(OUT_DIR, "report.md"))
    ap.add_argument("--accuracy", default=os.path.join(OUT_DIR, "accuracy.jsonl"),
                    help="accuracy records to report (default bench/out/accuracy.jsonl)")
    a = ap.parse_args()

    acc = load(a.accuracy)
    spd = load(os.path.join(OUT_DIR, "speed.jsonl"))
    bat = load(os.path.join(OUT_DIR, "batch.jsonl"))
    mem = load(os.path.join(OUT_DIR, "memory.jsonl"))
    sizes = {}
    if os.path.exists(CANDS):
        with open(CANDS, encoding="utf-8") as f:
            sizes = {c["file"]: c["bytes"] for c in json.load(f)}

    info = {}
    for src, recs in (("accuracy", acc), ("speed", spd), ("batch", bat), ("memory", mem)):
        for o in recs:
            if o.get("type") == "run_info" and o.get("info"):
                info.setdefault("cli", o["info"].splitlines()[-1])
                info.setdefault(src, o.get("ts", ""))

    cells, fres = {}, {}
    for o in acc:
        if o.get("type") == "set_result" and "variant" in o:
            k = (o["model"], o["variant"])
            if k not in cells or o["ts"] > cells[k]["ts"]:
                cells[k] = o
        if o.get("type") == "file_result":
            fres[(o["model"], o["variant"], o["file"])] = o
    models = [m for m in MODEL_ORDER if any(k[0] == m for k in cells)]

    spd_done = {}
    for o in spd:
        if o.get("type") == "speed_config_done":
            spd_done[o["config"]] = o
    bat_rows = [o for o in bat if o.get("type") == "batch"]
    mem_rows = {o["model"]: o for o in mem if o.get("type") == "memory"}

    def mark(r):
        return " †" if r and (r.get("failed_files") or r.get("invocation_failures")) else ""

    def wcell(r):
        return "-" if r is None or r.get("wer") is None else pct(r["wer"]) + mark(r)

    L = ["# STT benchmark report: Parakeet Ultra product model vs references", ""]
    L.append("## Header")
    L.append("")
    L.append(f"- Engine build (`vocaret-cli info`): `{info.get('cli', 'n/a')}`")
    L.append(f"- Date: {(info.get('accuracy') or 'n/a')[:10]} (run timestamps in the jsonl files).")
    L.append("- Hardware: Intel i7-9700K, 8 cores, 16 GB RAM, no GPU used.")
    L.append("- Accuracy: default threads (no `--threads` flag; the engine default is all physical cores, 8 here). Built-in VAD (no `--vad-model`). Standard cells use `--cleanup off`; product cleanup-on cells use the default cleanup.")
    L.append("- Speed: `--threads 4` and default threads, realtime, partials on, `--cleanup off`, built-in VAD. Clips are the subset with 1.5 s digital silence appended. Runs alone on the machine.")
    L.append("- Batch decode: one 10.7 s EN clip passed 4 times in one invocation (`--no-partials --vad off --cleanup off`), 4 and 8 threads. Reported number = minimum decode_ms_total of the last 3 runs.")
    L.append("- Memory: peak working set of one batch run over one EN file, default threads (method in the memory section).")
    L.append("- Normalisation: bench/wer.py. WER and CER are total errors over total reference words/characters. Whisper writes digits where references spell numbers out, which inflates WER slightly for Whisper rows.")
    L.append("- Mixed sentences are SYNTHETIC (Piper TTS), see bench/data/README.md. Vocabulary is each file's .vocab at the default boost.")
    L.append("- `†` = failed files or non-zero CLI exits in that cell; failed files count their reference words as errors. Sources: bench/out/accuracy.jsonl, speed.jsonl, batch.jsonl, memory.jsonl.")
    L.append("")

    def set_table(title, c_bi, c_pin, pin_label):
        L.append(f"## {title}")
        L.append("")
        L.append(f"| model | family | files | empty | failed | bilingual WER | bilingual CER | bilingual lang acc | pinned {pin_label} WER | pinned CER | cost of bilingual (WER pts) |")
        L.append("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
        for m in models:
            b, p = cells.get((m, c_bi)), cells.get((m, c_pin))
            ref = b or p
            if ref is None:
                continue
            cost = "-"
            if b and p and b.get("wer") is not None and p.get("wer") is not None:
                cost = f"{100 * (b['wer'] - p['wer']):+.1f}"
            L.append("| {m} | {fa} | {f}/{fr} | {e} | {fl} | {bw} | {bc} | {la} | {pw} | {pc} | {c} |".format(
                m=m, fa=FAMILY.get(m, ""), f=ref.get("files"), fr=ref.get("files_requested"),
                e=(b or p).get("empty_outputs"), fl=(b or p).get("failed_files"),
                bw=wcell(b), bc=pct(b.get("cer")) if b else "-", la=pct(b.get("lang_accuracy")) if b else "-",
                pw=wcell(p), pc=pct(p.get("cer")) if p else "-", c=cost))
        L.append("")

    set_table("EN set (40 files), cleanup off", "en_bi", "en_pin", "en")
    set_table("DE set (40 files), cleanup off", "de_bi", "de_pin", "de")

    L.append("## Switch set (20 files, EN+DE concatenated), cleanup off")
    L.append("")
    L.append("| model | family | files | empty | failed | WER | CER | exact language sequence | files with both languages |")
    L.append("|---|---|---:|---:|---:|---:|---:|---:|---:|")
    for m in models:
        r = cells.get((m, "switch_bi"))
        if r is None:
            continue
        L.append("| {m} | {fa} | {f}/{fr} | {e} | {fl} | {w} | {c} | {la} | {bl}/{f} |".format(
            m=m, fa=FAMILY.get(m, ""), f=r.get("files"), fr=r.get("files_requested"), e=r.get("empty_outputs"),
            fl=r.get("failed_files"), w=wcell(r), c=pct(r.get("cer")), la=pct(r.get("lang_accuracy")),
            bl=r.get("both_langs_files")))
    L.append("")

    L.append("## Mixed set (36 SYNTHETIC code-switching sentences), cleanup off")
    L.append("")
    L.append("| model | family | files | empty | failed | no vocab WER | no vocab CER | no vocab term recall | with vocab WER | with vocab CER | with vocab term recall |")
    L.append("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    for m in models:
        n, v = cells.get((m, "mixed_novocab")), cells.get((m, "mixed_vocab"))
        ref = n or v
        if ref is None:
            continue
        L.append("| {m} | {fa} | {f}/{fr} | {e} | {fl} | {nw} | {nc} | {nt} | {vw} | {vc} | {vt} |".format(
            m=m, fa=FAMILY.get(m, ""), f=ref.get("files"), fr=ref.get("files_requested"), e=(n or v).get("empty_outputs"),
            fl=(n or v).get("failed_files"), nw=wcell(n), nc=pct(n.get("cer")) if n else "-",
            nt=pct(n.get("term_recall")) if n else "-", vw=wcell(v), vc=pct(v.get("cer")) if v else "-",
            vt=pct(v.get("term_recall")) if v else "-"))
    L.append("")

    L.append("## Product model: cleanup off vs default cleanup")
    L.append("")
    L.append("| set | cleanup off WER | default cleanup WER | delta (pts) | files where cleanup changed the words | examples (file: off -> on) |")
    L.append("|---|---:|---:|---:|---:|---|")
    pairs = [("EN", "en_bi", "cleanon_en"), ("DE", "de_bi", "cleanon_de"), ("switch", "switch_bi", "cleanon_switch"),
             ("mixed + vocab", "mixed_vocab", "cleanon_mixed_vocab")]
    for label, off_cell, on_cell in pairs:
        off, on = cells.get((PRODUCT, off_cell)), cells.get((PRODUCT, on_cell))
        if off is None or on is None:
            L.append(f"| {label} | {'-' if off is None else pct(off.get('wer'))} | {'-' if on is None else pct(on.get('wer'))} | - | - | - |")
            continue
        delta = (on["wer"] - off["wer"]) * 100 if off.get("wer") is not None and on.get("wer") is not None else None
        changed, examples = 0, []
        for (m, cell, name), r in fres.items():
            if m != PRODUCT or cell != off_cell:
                continue
            r2 = fres.get((PRODUCT, on_cell, name))
            if r2 is None:
                continue
            if words(r["hyp"]) != words(r2["hyp"]):
                changed += 1
                if len(examples) < 3:
                    examples.append(f"{name}: `{r['hyp'][:70]}` -> `{r2['hyp'][:70]}`")
        L.append(f"| {label} | {pct(off.get('wer'))}{mark(off)} | {pct(on.get('wer'))}{mark(on)} | {num(delta, 1) if delta is not None else '-'} | {changed} | {'; '.join(examples) or '-'} |")
    L.append("")

    # Large sets, degraded copies and recorded voices: the cells an engine change is judged by.
    extended = [c for c in sorted({k[1] for k in cells if k[0] == PRODUCT}) if c not in CELL_ORDER]
    order = {"large": 0, "pink20": 1, "pink10": 2, "babble10": 3, "quiet30": 4, "clip12": 5}
    extended.sort(key=lambda c: (c.startswith("voice"), order.get(c.split("_", 1)[-1], 9), c))
    if extended:
        L.append("## Product model: large sets, degraded audio, recorded voices")
        L.append("")
        L.append("WER with the 95% interval from resampling the files. Punctuation and capitals are F1 over the "
                 "words both texts share. Degraded sets are copies of 100 files of the large set "
                 "(bench/build_noisy.py); compare them with bench/compare.py, which pairs the files.")
        L.append("")
        L.append("| cell | files | WER | 95% interval | sentence-end F1 | comma F1 | capital F1 | term recall | commands right / expected | false commands |")
        L.append("|---|---:|---:|---|---:|---:|---:|---:|---:|---:|")
        for c in extended:
            r = cells[(PRODUCT, c)]
            ci = r.get("wer_ci95")
            cmd = r.get("commands") or {}
            L.append("| {c} | {f} | {w} | {ci} | {e} | {co} | {ca} | {t} | {cr} | {cf} |".format(
                c=c, f=r.get("files"), w=wcell(r), ci=f"{pct(ci[0])} to {pct(ci[1])}" if ci else "-",
                e=pct(r.get("sentence_end_f1")), co=pct(r.get("comma_f1")), ca=pct(r.get("capital_f1")),
                t=pct(r.get("term_recall")), cr=f"{cmd['right']} / {cmd['expected']}" if cmd else "-",
                cf=cmd.get("false", "-") if cmd else "-"))
        L.append("")

    L.append("## Speed and latency (subset: 6 EN + 6 DE + 6 mixed, realtime, partials on, --cleanup off; clips + 1.5 s silence)")
    L.append("")
    if not spd_done:
        L.append("No speed records yet.")
    else:
        L.append("| configuration | threads | files ok / failed | empty | first partial ms (mean) | final latency ms (mean) | final latency ms (max) | partials per file (mean) | RTF (incl. partials) | model load ms (mean) | subset WER | subset term recall |")
        L.append("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
        labels = []
        for m in MODEL_ORDER:
            labels += [m, m + "@4threads"]
        labels.append(PRODUCT + "@spec-final-off")
        for c in labels:
            s = spd_done.get(c)
            if s is None:
                continue
            L.append("| {c} | {t} | {ok}/{fl} | {e} | {fp} | {fm} | {fx} | {np} | {rtf} | {ld} | {w} | {tr} |".format(
                c=c, t=s.get("threads"), ok=s.get("files_ok"), fl=s.get("failed_files"), e=s.get("empty_outputs"),
                fp=num(s.get("first_partial_ms_mean")), fm=num(s.get("final_latency_mean_ms")),
                fx=num(s.get("final_latency_max_ms")), np=num(s.get("n_partials_mean"), 1),
                rtf=num(s.get("rtf"), 3), ld=num(s.get("model_load_ms_mean")),
                w=pct(s.get("subset_wer")), tr=pct(s.get("subset_term_recall"))))
    L.append("")

    L.append("## Batch decode (10.7 s EN clip, 4 runs in one invocation, `--no-partials --vad off --cleanup off`)")
    L.append("")
    if not bat_rows:
        L.append("No batch records yet.")
    else:
        L.append("| model | threads | decode ms per run (runs 1-4) | min of last 3 (ms) | model load ms | exit |")
        L.append("|---|---:|---|---:|---:|---:|")
        for m in MODEL_ORDER:
            for t in (4, 8):
                r = next((o for o in bat_rows if o["model"] == m and o["threads"] == t), None)
                if r is None:
                    continue
                L.append("| {m} | {t} | {d} | {mn} | {ld} | {ec} |".format(
                    m=m, t=t, d=", ".join(str(x) for x in r.get("decode_ms_each_run") or []) or "-",
                    mn=num(r.get("decode_ms_min_last3")), ld=num(r.get("model_load_ms")), ec=r.get("exit_code")))
    L.append("")

    L.append("## Memory (peak working set, one batch run of one EN file, default threads)")
    L.append("")
    if not mem_rows:
        L.append("No memory records yet.")
    else:
        L.append("| model | family | file size (MB) | peak working set (MB) | exit code |")
        L.append("|---|---|---:|---:|---:|")
        for m in MODEL_ORDER:
            r = mem_rows.get(m)
            if r is None:
                continue
            pk = r.get("peak_working_set_bytes")
            L.append("| {m} | {fa} | {sz} | {pk} | {ec} |".format(
                m=m, fa=FAMILY.get(m, ""), sz=num((sizes.get(m) or 0) / 1e6), pk=num(pk / 1e6, 0) if pk else "-",
                ec=r.get("exit_code")))
        L.append("")
        L.append("Method: System.Diagnostics.Process started by bench/peak_mem.ps1, polled every 20 ms; the highest PeakWorkingSet64 seen while the process ran is reported.")
    L.append("")

    L.append("## Anomalies (heuristic flags per file)")
    L.append("")
    L.append("Flags: `empty`, `wrong_language` (text but detected languages not the set language), `looping` (a word trigram repeated 4+ times), `too_long` (more than 2x the reference words + 5).")
    L.append("")
    L.append("| model | cell | flag counts | examples (file: flags, detected) |")
    L.append("|---|---|---|---|")
    grouped = {}
    for r in fres.values():
        if r.get("flags"):
            grouped.setdefault((r["model"], r["variant"]), []).append(r)
    any_flag = False
    for m in models:
        for cell in CELL_ORDER:
            cr = cells.get((m, cell))
            if cr is None or not cr.get("anomaly_counts"):
                continue
            any_flag = True
            ex = "; ".join(f"{r['file']}: {','.join(r['flags'])} {r.get('languages')}"
                           for r in grouped.get((m, cell), [])[:4])
            L.append(f"| {m} | {cell} | {', '.join(f'{k} {v}' for k, v in cr['anomaly_counts'].items())} | {ex or '-'} |")
    if not any_flag:
        L.append("| none | - | none | - |")
    L.append("")

    L.append("## Failures (non-zero exit, timeouts, missing summaries)")
    L.append("")
    fails = [(k, r) for k, r in cells.items() if r.get("failed_files") or r.get("invocation_failures")]
    bad_speed = [s for s in spd_done.values() if s.get("failed_files")]
    bad_batch = [b for b in bat_rows if b.get("exit_code")]
    if not fails and not bad_speed and not bad_batch:
        L.append("None.")
    else:
        for (m, cell), r in sorted(fails):
            f0 = (r.get("failures") or [{}])[0]
            L.append(f"- accuracy {m} {cell}: failed {r.get('failed_files')}, non-zero invocations {r.get('invocation_failures')}, first: exit {f0.get('exit_code', '-')}")
        for s in bad_speed:
            L.append(f"- speed {s['config']}: failed {s.get('failed_files')} files")
        for b in bad_batch:
            L.append(f"- batch {b['model']} threads {b['threads']}: exit {b['exit_code']}")
    L.append("")

    text = "\n".join(L) + "\n"
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(text)


if __name__ == "__main__":
    main()
