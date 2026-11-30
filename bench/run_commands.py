"""Voice-command precision and coverage on text (stdlib only; needs a static build of vocaret-cli).

The cleanup stage decides from the recognised words alone whether a sentence is dictation or a
voice command, so that decision can be measured without audio. The sentences are in
native/tests/corpus:

  dictation-general.<lang>.txt        ordinary chat messages
  dictation-short.<lang>.txt          short everyday replies ("Never mind.", "Send me the link.")
  dictation-instructions*.<lang>.txt  instructions to an assistant or a colleague that use the
                                      same verbs as the commands ("Delete the old logs.")
      Every line is dictation. Counted per file:
        command      a voice command was reported (the sentence is withheld from the text).
                     "applies" are the ones a host would act on without finding anything in the
                     draft first (send, clear, undo, ...) or whose target stands earlier in the
                     same utterance; the rest are dictated after all when the target is not in
                     the draft.
        reformatted  no command, but a line break or a list item was put into the text
        altered      no command, but words were removed or rewritten
  command-phrasings*.<lang>.tsv       <command><TAB><what people say for it>, the whole utterance
      Counted per command: right, wrong (another command) and missed (dictated). The "-varied"
      files were written to avoid the usual forms ("New line.", "Send it."), so their counts are
      the harder test.
Every dictation-*.txt and command-phrasings*.tsv file in the folder is read.

native/tests/corpus/expected.json holds the counts of the current engine. --check fails when a
count got worse and says so when one got better; --update writes the current counts.

Usage
  python bench/run_commands.py [--cli PATH] [--check | --update] [--show N] [--out FILE]
"""
import argparse, glob, json, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import wer  # noqa: E402
from run_bench import COMMAND_NAMES  # noqa: E402

ROOT = os.path.dirname(HERE)
CORPUS = os.path.join(ROOT, "native", "tests", "corpus")
EXPECTED = os.path.join(CORPUS, "expected.json")
LANGS = ("en", "de")
# Commands a host applies without looking anything up in the draft.
NO_TARGET = {"new_line", "new_paragraph", "undo", "delete_last_word", "delete_last_sentence",
             "bullet_list", "numbered_list", "send", "clear"}


def find_cli(arg):
    if arg:
        return arg
    for name in ("vocaret-cli.exe", "vocaret-cli"):
        p = os.path.join(ROOT, "native", "build", name)
        if os.path.exists(p):
            return p
    sys.exit("no vocaret-cli in native/build: build it, or pass --cli")


def cleanup(cli, lang, utterances):
    """One result dict per utterance, in order."""
    p = subprocess.run([cli, "cleanup", "--lang", lang], input=("\n".join(utterances) + "\n").encode("utf-8"),
                       capture_output=True)
    if p.returncode != 0:
        sys.exit(f"{cli} cleanup failed ({p.returncode}): {p.stderr.decode('utf-8', 'replace').strip()}")
    out = [json.loads(line) for line in p.stdout.decode("utf-8").splitlines() if line.startswith("{")]
    if len(out) != len(utterances):
        sys.exit(f"cleanup returned {len(out)} results for {len(utterances)} utterances")
    return out


def read_lines(path):
    with open(path, encoding="utf-8") as f:
        return [line.strip() for line in f if line.strip() and not line.startswith("#")]


def contains_words(text, target):
    t = wer.normalize(target)
    return bool(t) and (" " + t + " ") in (" " + wer.normalize(text) + " ")


def dictation(cli, lang, name, records):
    lines = read_lines(os.path.join(CORPUS, name))
    counts = {"lines": len(lines), "commands": 0, "applies": 0, "reformatted": 0, "altered": 0}
    by_command = {}
    for line, r in zip(lines, cleanup(cli, lang, lines)):
        rec = {"type": "dictation", "file": name, "lang": lang, "in": line, "text": r["text"], "result": "clean"}
        if r["command"]:
            cmd = COMMAND_NAMES.get(r["command"], str(r["command"]))
            applies = cmd in NO_TARGET or contains_words(r["text"], r.get("command_target", ""))
            rec.update(result="command", command=cmd, applies=applies, target=r.get("command_target", ""),
                       replacement=r.get("command_replacement", ""))
            counts["commands"] += 1
            counts["applies"] += int(applies)
            by_command[cmd] = by_command.get(cmd, 0) + 1
        elif "\n" in r["text"]:
            rec["result"] = "reformatted"
            counts["reformatted"] += 1
        elif wer.normalize(r["text"]) != wer.normalize(line):
            rec["result"] = "altered"
            counts["altered"] += 1
        records.append(rec)
    counts["by_command"] = dict(sorted(by_command.items()))
    return counts


def phrasings(cli, lang, name, records):
    rows = [line.split("\t", 1) for line in read_lines(os.path.join(CORPUS, name))]
    bad = [r for r in rows if len(r) != 2 or r[0] not in COMMAND_NAMES.values()]
    if bad:
        sys.exit(f"{name}: not '<command><TAB><utterance>': {bad[0]}")
    counts = {"lines": len(rows), "right": 0, "wrong": 0, "missed": 0}
    by_command = {}
    for (want, line), r in zip(rows, cleanup(cli, lang, [u for _, u in rows])):
        got = COMMAND_NAMES.get(r["command"], "") if r["command"] else ""
        result = "right" if got == want else ("wrong" if got else "missed")
        counts[result] += 1
        c = by_command.setdefault(want, {"right": 0, "total": 0})
        c["total"] += 1
        c["right"] += int(result == "right")
        records.append({"type": "phrasing", "file": name, "lang": lang, "in": line, "want": want, "got": got,
                        "text": r["text"], "result": result})
    counts["by_command"] = by_command
    return counts


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", help="vocaret-cli to use (default: native/build)")
    ap.add_argument("--check", action="store_true", help="fail when a count is worse than expected.json")
    ap.add_argument("--update", action="store_true", help="write the current counts to expected.json")
    ap.add_argument("--show", type=int, default=0, help="print up to N examples per file and kind")
    ap.add_argument("--out", help="write one JSON record per sentence to this file")
    a = ap.parse_args()
    cli = find_cli(a.cli)

    records, summary = [], {}
    for lang in LANGS:
        for path in sorted(glob.glob(os.path.join(CORPUS, f"dictation-*.{lang}.txt"))):
            name = os.path.basename(path)
            summary[name] = dictation(cli, lang, name, records)
        for path in sorted(glob.glob(os.path.join(CORPUS, f"command-phrasings*.{lang}.tsv"))):
            name = os.path.basename(path)
            summary[name] = phrasings(cli, lang, name, records)

    print("Dictation that must stay dictation")
    print(f"  {'file':36} {'lines':>5} {'command':>8} {'applies':>8} {'reformatted':>12} {'altered':>8}")
    for name, c in summary.items():
        if name.startswith("dictation"):
            print(f"  {name:36} {c['lines']:5} {c['commands']:8} {c['applies']:8} {c['reformatted']:12} {c['altered']:8}"
                  + ("   " + ", ".join(f"{k} {v}" for k, v in c["by_command"].items()) if c["by_command"] else ""))
    print("Commands as people say them")
    for name, c in summary.items():
        if name.startswith("command"):
            print(f"  {name:36} {c['lines']:5} right {c['right']}, wrong {c['wrong']}, missed {c['missed']}")
            print("    " + ", ".join(f"{k} {v['right']}/{v['total']}" for k, v in c["by_command"].items()))
    if a.show:
        for name in summary:
            for result in ("command", "reformatted", "altered", "wrong", "missed"):
                ex = [r for r in records if r["file"] == name and r["result"] == result][:a.show]
                if ex:
                    print(f"{name}: {result}")
                    for r in ex:
                        detail = r.get("command") or r.get("got") or ""
                        print(f"    {r['in']!r} -> {r['text']!r}" + (f" [{detail}]" if detail else ""))
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, "w", encoding="utf-8", newline="\n") as f:
            for r in records:
                f.write(json.dumps(r, ensure_ascii=False) + "\n")

    # Lower is better for these, higher for "right".
    current = {name: ({k: c[k] for k in ("commands", "applies", "reformatted", "altered")}
                      if name.startswith("dictation") else {"right": c["right"]})
               for name, c in summary.items()}
    if a.update:
        with open(EXPECTED, "w", encoding="utf-8", newline="\n") as f:
            json.dump(current, f, indent=2, sort_keys=True)
            f.write("\n")
        print(f"wrote {EXPECTED}")
        return 0
    if a.check:
        with open(EXPECTED, encoding="utf-8") as f:
            expected = json.load(f)
        worse, better = [], []
        for name, cur in current.items():
            for key, value in cur.items():
                exp = expected.get(name, {}).get(key)
                if exp is None:
                    worse.append(f"{name}: no expected count for '{key}' (run with --update)")
                    continue
                delta = (exp - value) if key == "right" else (value - exp)
                if delta > 0:
                    worse.append(f"{name}: {key} {value}, expected {exp}")
                elif delta < 0:
                    better.append(f"{name}: {key} {value}, expected {exp}")
        for line in better:
            print("better: " + line)
        if better and not worse:
            print("Counts improved: run  python bench/run_commands.py --update  and commit expected.json.")
        if worse:
            for line in worse:
                print("WORSE: " + line, file=sys.stderr)
            return 1
        print("check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
