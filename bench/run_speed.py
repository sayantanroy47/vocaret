"""Speed, batch-decode and memory runner for parlance-cli (stdlib + numpy/soundfile from the venv).

Run 3. Refuses to start while cl, ninja, cmake, cargo, rustc or link runs, or while
bench/out/HOLD_SPEED exists.

SPEED (bench/out/speed.jsonl): subset = first 6 en, first 6 de, first 6 mixed (sorted by name,
mixed with each file's .vocab). Clips are the ORIGINAL clips with 1.5 s of digital silence
appended, written under bench/data/rt/ (originals untouched). Each file is one invocation:
--realtime --json --lang en,de --cleanup off, partials on, built-in VAD (no --vad-model).
One discarded warm-up per configuration. Configurations: each of the 5 models at default threads,
each of the 5 at --threads 4, and the product model with PARLANCE_SPEC_FINAL=0 (default threads).

BATCH (bench/out/batch.jsonl): one 10.7 s EN clip (fleurs-en-01660) passed 4 times in one
invocation with --no-partials --vad off --cleanup off, for each model at 4 and 8 threads.
Reported number: minimum decode_ms_total of the last 3 runs.

MEMORY (bench/out/memory.jsonl): peak working set of one batch run over one EN file per model
(--no-partials, default threads, built-in VAD), read with bench/peak_mem.ps1 (System.Diagnostics
.Process polled every 20 ms; PeakWorkingSet64 keeps the highest value seen).

Usage: python bench/run_speed.py [--skip-speed] [--skip-batch] [--skip-memory] [--resume]
"""
import argparse, datetime, glob, json, os, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import wer  # noqa: E402
import run_bench as rb  # noqa: E402
import numpy as np  # noqa: E402
import soundfile as sf  # noqa: E402

ROOT = rb.ROOT
MODELS = rb.MODELS
DATA = rb.DATA
OUT = rb.OUT
RT = DATA + "/rt"
PRODUCT = rb.PRODUCT
MODEL_LIST = rb.MODEL_ORDER
THREADS = 4
SILENCE_S = 1.5
SR = 16000
BUSY = ["cl.exe", "ninja.exe", "cmake.exe", "cargo.exe", "rustc.exe", "link.exe"]
PEAK_PS1 = ROOT + "/bench/peak_mem.ps1"
BATCH_CLIP = DATA + "/en/fleurs-en-01660.wav"
HARDWARE = "Intel i7-9700K, 8 cores, 16 GB RAM, no GPU used (as stated in the run brief, not re-measured)"


def now():
    return datetime.datetime.now().astimezone().isoformat(timespec="seconds")


def busy_processes():
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    found = set()
    for line in out.splitlines():
        if line.strip():
            name = line.split(",")[0].strip('"').lower()
            if name in BUSY:
                found.add(name)
    return sorted(found)


def ensure_rt():
    """Write silence-padded copies of the subset clips under bench/data/rt/<set>/."""
    subset = {}
    for s in ("en", "de", "mixed"):
        files = sorted(glob.glob(f"{DATA}/{s}/*.wav"))[:6]
        subset[s] = []
        os.makedirs(f"{RT}/{s}", exist_ok=True)
        for src in files:
            name = os.path.basename(src)[:-4]
            dst = f"{RT}/{s}/{name}.wav"
            if not os.path.exists(dst):
                audio, sr = sf.read(src, dtype="float32")
                assert sr == SR and audio.ndim == 1, f"unexpected format {src}"
                pad = np.zeros(int(SILENCE_S * SR), dtype=np.float32)
                sf.write(dst, np.concatenate([audio, pad]), SR, subtype="PCM_16")
            for ext in (".txt", ".vocab"):
                if os.path.exists(src[:-4] + ext) and not os.path.exists(f"{RT}/{s}/{name}{ext}"):
                    shutil.copy(src[:-4] + ext, f"{RT}/{s}/{name}{ext}")
            subset[s].append(dst.replace("\\", "/"))
    return subset


def fpm(v):
    return None if v is None or v < 0 else v


def speed_config(cli, label, model, threads, env_extra, writer, subset):
    base = {"pass": "speed", "config": label, "model": model,
            "threads": threads or "default", "env": env_extra or {}}
    common = ["transcribe", "--model", MODELS + "/" + model, "--lang", "en,de", "--realtime", "--json",
              "--cleanup", "off"]
    if threads:
        common += ["--threads", str(threads)]
    env = dict(os.environ)
    env.update(env_extra or {})
    code, _, se, wall, cmdline = run_cli_env(cli, common + [subset["en"][0]], env)  # warm-up, discarded
    writer.write({"type": "warmup", "ts": now(), **base, "command": cmdline, "exit_code": code,
                  "wall_s": wall, "stderr_tail": se[-800:]})
    rows = []
    for setname in ("en", "de", "mixed"):
        for wav in subset[setname]:
            args = common[:]
            if setname == "mixed":
                args += ["--vocab-file", wav[:-4] + ".vocab"]
            args.append(wav)
            code, so, se, wall, cmdline = run_cli_env(cli, args, env)
            name = os.path.basename(wav)[:-4]
            summ = rb.parse_summaries(so).get(wav)
            if summ is None:
                writer.write({"type": "file_error", "ts": now(), **base, "set": setname, "file": name,
                              "command": cmdline, "exit_code": code, "stderr_tail": se[-1500:]})
                rows.append({"set": setname, "file": name, "failed": True})
                continue
            fl = summ.get("final_latency_ms") or {}
            ref = rb.read_text(wav[:-4] + ".txt").strip()
            hyp = summ.get("text", "")
            s = wer.score(ref, hyp)
            row = {"type": "speed_file", "ts": now(), **base, "set": setname, "file": name,
                   "first_partial_ms": fpm(summ.get("first_partial_ms")), "n_partials": summ.get("n_partials"),
                   "final_latency_mean_ms": fl.get("mean"), "final_latency_max_ms": fl.get("max"),
                   "decode_ms_total": summ.get("decode_ms_total"), "audio_ms": summ.get("audio_ms"),
                   "rtf": summ.get("rtf"), "model_load_ms": summ.get("model_load_ms"),
                   "languages": summ.get("languages"), "backend": summ.get("backend"),
                   "model_type": summ.get("model_type"), "ref": ref, "hyp": hyp,
                   "wer": s["wer"], "errors": s["errors"], "ref_words": s["ref_words"],
                   "command": cmdline, "exit_code": code, "wall_s": wall, "failed": False}
            if setname == "mixed":
                terms = [t.strip() for t in rb.read_text(wav[:-4] + ".vocab").splitlines() if t.strip()]
                hits, total = wer.term_hits(terms, hyp)
                row["term_hits"], row["term_total"] = hits, total
            rows.append(row)
            writer.write(row)
    ok = [r for r in rows if not r.get("failed")]

    def mean(key):
        vals = [r[key] for r in ok if r.get(key) is not None]
        return sum(vals) / len(vals) if vals else None

    fx = [r["final_latency_max_ms"] for r in ok if r.get("final_latency_max_ms") is not None]
    audio = sum(r["audio_ms"] or 0 for r in ok)
    dec = sum(r["decode_ms_total"] or 0 for r in ok)
    ref_words = sum(r["ref_words"] for r in ok)
    errors = sum(r["errors"] for r in ok)
    writer.write({"type": "speed_config_done", "ts": now(), **base, "files": len(rows), "files_ok": len(ok),
                  "failed_files": len(rows) - len(ok),
                  "empty_outputs": sum(1 for r in ok if not (r["hyp"] or "").strip()),
                  "first_partial_ms_mean": mean("first_partial_ms"),
                  "final_latency_mean_ms": mean("final_latency_mean_ms"),
                  "final_latency_max_ms": max(fx) if fx else None,
                  "n_partials_mean": mean("n_partials"),
                  "rtf": dec / audio if audio else None,
                  "model_load_ms_mean": mean("model_load_ms"),
                  "subset_wer": errors / ref_words if ref_words else None,
                  "subset_ref_words": ref_words, "subset_errors": errors,
                  "subset_term_recall": (sum(r.get("term_hits", 0) for r in ok) /
                                         max(1, sum(r.get("term_total", 0) for r in ok))) if ok else None})
    print(f"speed {label}: {len(ok)}/{len(rows)} ok", file=sys.stderr)


def run_cli_env(cli, args, env):
    cmd = [cli] + args
    t0 = time.time()
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace",
                           timeout=rb.TIMEOUT_S, env=env)
        code, so, se = p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as e:
        code = -9
        so = e.stdout.decode("utf-8", "replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        se = ((e.stderr.decode("utf-8", "replace") if isinstance(e.stderr, bytes) else (e.stderr or "")) + "\nTIMEOUT")
    return code, so, se, round(time.time() - t0, 2), subprocess.list2cmdline(cmd)


def batch_decode(cli, model, threads, writer):
    base = {"pass": "batch", "model": model, "threads": threads}
    args = ["transcribe", "--model", MODELS + "/" + model, "--lang", "en,de", "--no-partials", "--vad", "off",
            "--cleanup", "off", "--json", "--threads", str(threads)] + [BATCH_CLIP] * 4
    code, so, se, wall, cmdline = run_cli_env(cli, args, dict(os.environ))
    sums = [json.loads(l) for l in so.splitlines() if l.startswith("{") and '"type":"summary"' in l]
    decodes = [s.get("decode_ms_total") for s in sums]
    last3 = decodes[-3:] if len(decodes) >= 3 else []
    writer.write({"type": "batch", "ts": now(), **base, "exit_code": code, "wall_s": wall,
                  "decode_ms_each_run": decodes, "model_load_ms": sums[0].get("model_load_ms") if sums else None,
                  "decode_ms_min_last3": min(last3) if last3 else None,
                  "audio_ms": sums[0].get("audio_ms") if sums else None,
                  "command": cmdline, "stderr_tail": se[-800:]})
    print(f"batch {model} t={threads}: {decodes}", file=sys.stderr)


def peak_memory(cli, model, wav, writer):
    argfile = OUT + "/_mem_args.txt"
    args = ["transcribe", "--model", MODELS + "/" + model, "--lang", "en,de", "--no-partials", "--json", wav]
    with open(argfile, "w", encoding="utf-8") as f:
        f.write(subprocess.list2cmdline(args))
    outp = OUT + "/_mem_stdout.txt"
    t0 = time.time()
    p = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", PEAK_PS1,
                        cli.replace("/", "\\"), argfile.replace("/", "\\"), outp.replace("/", "\\")],
                       capture_output=True, text=True, timeout=rb.TIMEOUT_S)
    peak, code = None, None
    for line in (p.stdout or "").splitlines():
        if line.startswith("PEAK_BYTES="):
            peak = int(line.split("=", 1)[1])
        if line.startswith("EXIT="):
            code = int(line.split("=", 1)[1])
    writer.write({"type": "memory", "ts": now(), "pass": "memory", "model": model, "file": os.path.basename(wav)[:-4],
                  "peak_working_set_bytes": peak, "exit_code": code, "wall_s": round(time.time() - t0, 2),
                  "method": "System.Diagnostics.Process polled every 20 ms, highest PeakWorkingSet64 kept (bench/peak_mem.ps1)",
                  "command": subprocess.list2cmdline([cli] + args), "ps_stderr_tail": (p.stderr or "")[-600:]})
    print(f"memory {model}: peak {peak} exit {code}", file=sys.stderr)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--skip-speed", action="store_true")
    ap.add_argument("--skip-batch", action="store_true")
    ap.add_argument("--skip-memory", action="store_true")
    ap.add_argument("--resume", action="store_true")
    a = ap.parse_args()

    if os.path.exists(OUT + "/HOLD_SPEED"):
        print(f"HOLD: {OUT}/HOLD_SPEED exists; not starting.", file=sys.stderr)
        sys.exit(4)
    busy = busy_processes()
    if busy:
        print(f"REFUSING to start: build processes running: {', '.join(busy)}. Wait and rerun.", file=sys.stderr)
        sys.exit(3)

    cli = rb.copy_cli()
    subset = ensure_rt()
    code, so, se, wall, cmdline = rb.run_cli(cli, ["info"])
    info_line = so.strip()

    if not a.skip_speed:
        out = OUT + "/speed.jsonl"
        done = set()
        if a.resume and os.path.exists(out):
            for line in open(out, encoding="utf-8"):
                try:
                    o = json.loads(line)
                except ValueError:
                    continue
                if o.get("type") == "speed_config_done":
                    done.add(o["config"])
        w = rb.Writer(out)
        w.write({"type": "run_info", "ts": now(), "pass": "speed", "cli": cli, "info": info_line,
                 "threads": "default and 4", "vad": "built-in (no --vad-model)", "cleanup": "off",
                 "subset": {k: [os.path.basename(f) for f in v] for k, v in subset.items()},
                 "clips": "originals + 1.5 s digital silence (bench/data/rt/)", "hardware": HARDWARE,
                 "resume": a.resume})
        configs = []
        for m in MODEL_LIST:
            configs.append((m, m, None, None))
            configs.append((m + "@4threads", m, THREADS, None))
        configs.append((PRODUCT + "@spec-final-off", PRODUCT, None, {"PARLANCE_SPEC_FINAL": "0"}))
        for label, model, threads, env_extra in configs:
            if label in done:
                print(f"skip (resume): {label}", file=sys.stderr)
                continue
            speed_config(cli, label, model, threads, env_extra, w, subset)
        w.write({"type": "run_done", "ts": now(), "pass": "speed"})

    if not a.skip_batch:
        w = rb.Writer(OUT + "/batch.jsonl")
        w.write({"type": "run_info", "ts": now(), "pass": "batch", "cli": cli, "info": info_line,
                 "clip": os.path.basename(BATCH_CLIP), "hardware": HARDWARE})
        for m in MODEL_LIST:
            for t in (4, 8):
                batch_decode(cli, m, t, w)
        w.write({"type": "run_done", "ts": now(), "pass": "batch"})

    if not a.skip_memory:
        w = rb.Writer(OUT + "/memory.jsonl")
        w.write({"type": "run_info", "ts": now(), "pass": "memory", "cli": cli, "info": info_line,
                 "hardware": HARDWARE, "threads": "default"})
        for m in MODEL_LIST:
            peak_memory(cli, m, subset["en"][0], w)
        w.write({"type": "run_done", "ts": now(), "pass": "memory"})


if __name__ == "__main__":
    main()
