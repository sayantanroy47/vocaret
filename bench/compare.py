"""Compare two accuracy runs file by file (stdlib only).

Both runs must cover the same audio files, typically the same cells before and after a change to
the engine:

  python bench/run_bench.py --cells en_large,de_large --out bench/out/before.jsonl
  ... change the engine, rebuild ...
  python bench/run_bench.py --cells en_large,de_large --out bench/out/after.jsonl
  python bench/compare.py bench/out/before.jsonl bench/out/after.jsonl

For every model and cell found in both files it prints the WER of each run, the difference and a
95% interval for that difference (files resampled together, so the comparison is paired), and how
many files got better or worse. A difference whose interval contains zero is not evidence of a
change. --a-model/--b-model and --a-cell/--b-cell compare one model or cell against another
within or across files (two models, or a clean set against its degraded copy).
"""
import argparse, json, sys, os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wer  # noqa: E402


def load(path):
    """(model, cell) -> {file: (errors, ref_words)}, the latest record of a file winning."""
    cells = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            try:
                o = json.loads(line)
            except ValueError:
                continue
            if o.get("type") == "file_result":
                cells.setdefault((o["model"], o["variant"]), {})[o["file"]] = (o["errors"], o["ref_words"])
    return cells


def compare(label, a, b):
    shared = sorted(set(a) & set(b))
    if len(shared) < 2:
        print(f"{label}: fewer than two files in common, skipped")
        return
    rows = [(a[f][0], b[f][0], a[f][1]) for f in shared]
    words = sum(r[2] for r in rows)
    if not words:
        # A set with empty references (noise alone): every word is a false one.
        print(f"{label}: no reference words; files with text A {sum(1 for r in rows if r[0])}, "
              f"B {sum(1 for r in rows if r[1])} of {len(rows)}; words A {sum(r[0] for r in rows)}, "
              f"B {sum(r[1] for r in rows)}")
        return
    delta, lo, hi = wer.bootstrap_delta(rows)
    better = sum(1 for r in rows if r[1] < r[0])
    worse = sum(1 for r in rows if r[1] > r[0])
    verdict = "no clear change" if lo <= 0 <= hi else ("B better" if hi < 0 else "B worse")
    note = "" if len(shared) == len(a) == len(b) else f"  ({len(shared)} of {len(a)}/{len(b)} files in common)"
    print(f"{label}: A {100 * sum(r[0] for r in rows) / words:.2f}%  B {100 * sum(r[1] for r in rows) / words:.2f}%  "
          f"difference {100 * delta:+.2f} [{100 * lo:+.2f}, {100 * hi:+.2f}] points  "
          f"files better {better}, worse {worse}, same {len(rows) - better - worse}  -> {verdict}{note}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("a", help="accuracy jsonl of run A")
    ap.add_argument("b", nargs="?", help="accuracy jsonl of run B (default: the same file as A)")
    ap.add_argument("--a-model"), ap.add_argument("--b-model")
    ap.add_argument("--a-cell"), ap.add_argument("--b-cell")
    args = ap.parse_args()
    A, B = load(args.a), load(args.b or args.a)
    one_to_one = not (args.a_model or args.b_model or args.a_cell or args.b_cell)
    if one_to_one and not args.b:
        ap.error("give a second file, or say what to compare with --a-model/--b-model/--a-cell/--b-cell")
    done = 0
    for (model, cell), files in sorted(A.items()):
        if args.a_model and model != args.a_model or args.a_cell and cell != args.a_cell:
            continue
        other = (args.b_model or model, args.b_cell or cell)
        if other not in B:
            continue
        label = f"{model} {cell}" if one_to_one else f"{model} {cell} vs {other[0]} {other[1]}"
        compare(label, files, B[other])
        done += 1
    if not done:
        sys.exit("nothing to compare: no model and cell found in both runs")


if __name__ == "__main__":
    main()
