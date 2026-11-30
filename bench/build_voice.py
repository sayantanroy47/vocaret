"""Build the recorded-voice sets bench/data/voice-en and voice-de from recordings.

The sentences are in bench/voice/prompts.txt. Recordings are WAV files named <id>.wav, one
directory per speaker and microphone setup, under bench/data/voice-raw/<speaker>/ (bench/record.py
writes them there). For every recording this writes, into bench/data/voice-<lang>/:

  <speaker>-<id>.wav       16 kHz mono PCM_16
  <speaker>-<id>.txt       the text the engine should produce: the cleanup stage applied to the
                           sentence as written (vocaret-cli cleanup), so the reference follows
                           the engine's own rules for commands, corrections and spoken symbols
  <speaker>-<id>.vocab     the sentence's vocabulary terms (scored for recall)
  <speaker>-<id>.command   the voice command the sentence gives, empty when it gives none

and reports recordings that are clipped or very quiet. bench/run_bench.py scores the sets as the
cells voice_en and voice_de.

Usage
  python bench/build_voice.py --check-prompts     # only check prompts.txt against the engine
  python bench/build_voice.py [--cli PATH]

Needs a static build of vocaret-cli; with recordings also numpy, scipy and soundfile.
"""
import argparse, glob, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import wer  # noqa: E402
import run_commands as rc  # noqa: E402
from run_bench import COMMAND_NAMES  # noqa: E402

PROMPTS = os.path.join(HERE, "voice", "prompts.txt")
DATA = os.path.join(HERE, "data").replace("\\", "/")
RAW = DATA + "/voice-raw"
SR = 16000
KINDS = ("plain", "term", "name", "command", "repair", "symbol")


def read_prompts(path=PROMPTS):
    """[{id, lang, kind, say, vocab: [..], command}] in file order."""
    out, seen = [], set()
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = [p.strip() for p in line.split("::")]
            head = parts[0].split()
            if len(head) != 2 or len(parts) < 2 or not parts[1]:
                sys.exit(f"{path}:{n}: expected '<id> <kind> :: <sentence> [:: <terms or command>]'")
            pid, kind = head
            m = re.fullmatch(r"(en|de)-[a-z]\d\d", pid)
            if not m or kind not in KINDS or pid in seen:
                sys.exit(f"{path}:{n}: bad or repeated id or kind: {pid} {kind}")
            seen.add(pid)
            extra = parts[2] if len(parts) > 2 else ""
            out.append({"id": pid, "lang": m.group(1), "kind": kind, "say": parts[1],
                        "vocab": [t.strip() for t in extra.split(",") if t.strip()] if kind != "command" else [],
                        "command": extra if kind == "command" else ""})
    return out


def expected(cli, prompts):
    """Adds `text` (what the engine should write) and `reports` (the command it should report)."""
    for lang in ("en", "de"):
        rows = [p for p in prompts if p["lang"] == lang]
        for p, r in zip(rows, rc.cleanup(cli, lang, [p["say"] for p in rows])):
            p["text"] = r["text"]
            p["reports"] = COMMAND_NAMES.get(r["command"], "") if r["command"] else ""
    return prompts


def check(prompts):
    """The list is consistent with the engine: commands are commands, nothing else is, and the
    vocabulary terms are in the expected text."""
    problems = []
    for p in prompts:
        if p["reports"] != p["command"]:
            problems.append(f"{p['id']}: reports '{p['reports'] or 'no command'}', the list says "
                            f"'{p['command'] or 'no command'}': {p['say']}")
        if p["kind"] in ("plain", "term", "name") and wer.normalize(p["text"]) != wer.normalize(p["say"]):
            problems.append(f"{p['id']}: the cleanup stage changes a {p['kind']} sentence: {p['say']!r} -> {p['text']!r}")
        hits, total = wer.term_hits(p["vocab"], p["text"])
        if hits != total:
            problems.append(f"{p['id']}: a vocabulary term is not in the expected text: {p['vocab']} / {p['text']!r}")
    return problems


def level_report(x):
    import numpy as np
    peak = float(np.max(np.abs(x))) if len(x) else 0.0
    clipped = float(np.mean(np.abs(x) >= 0.999)) if len(x) else 0.0
    loud = float(np.percentile(np.abs(x), 99.9)) if len(x) else 0.0
    notes = []
    if clipped > 0.001:
        notes.append(f"clipped ({100 * clipped:.1f}% of samples at full scale)")
    if loud < 0.02:
        notes.append(f"very quiet (loud samples at {loud:.3f} of full scale)")
    if len(x) < SR // 2:
        notes.append("shorter than half a second")
    return peak, notes


def build(prompts):
    import numpy as np
    import soundfile as sf
    from scipy.signal import resample_poly
    by_id = {p["id"]: p for p in prompts}
    speakers = sorted(d for d in glob.glob(RAW + "/*") if os.path.isdir(d))
    if not speakers:
        sys.exit(f"no recordings under {RAW}: record some with  python bench/record.py")
    written, warnings = {"en": 0, "de": 0}, []
    for d in speakers:
        speaker = os.path.basename(d)
        for path in sorted(glob.glob(d + "/*.wav")):
            pid = os.path.basename(path)[:-4]
            p = by_id.get(pid)
            if p is None:
                warnings.append(f"{speaker}/{pid}.wav: no such sentence in prompts.txt, skipped")
                continue
            x, sr = sf.read(path, dtype="float32", always_2d=True)
            x = x.mean(axis=1)
            if sr != SR:
                g = np.gcd(int(sr), SR)
                x = resample_poly(x, SR // g, int(sr) // g).astype(np.float32)
            _, notes = level_report(x)
            if notes:
                warnings.append(f"{speaker}/{pid}.wav: " + ", ".join(notes))
            out = f"{DATA}/voice-{p['lang']}"
            os.makedirs(out, exist_ok=True)
            base = f"{out}/{speaker}-{pid}"
            sf.write(base + ".wav", np.clip(x, -1.0, 1.0), SR, subtype="PCM_16")
            for ext, text in ((".txt", p["text"]), (".vocab", "\n".join(p["vocab"])), (".command", p["command"])):
                with open(base + ext, "w", encoding="utf-8", newline="\n") as f:
                    f.write(text + "\n" if text else "")
            written[p["lang"]] += 1
    for w in warnings:
        print("note: " + w)
    print(f"{len(speakers)} speaker folder(s): voice-en {written['en']} files, voice-de {written['de']} files")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", help="vocaret-cli to use (default: native/build)")
    ap.add_argument("--check-prompts", action="store_true", help="check prompts.txt against the engine and exit")
    a = ap.parse_args()
    prompts = expected(rc.find_cli(a.cli), read_prompts())
    problems = check(prompts)
    for line in problems:
        print("prompts.txt: " + line, file=sys.stderr)
    if problems:
        return 1
    if a.check_prompts:
        kinds = {}
        for p in prompts:
            kinds[(p["lang"], p["kind"])] = kinds.get((p["lang"], p["kind"]), 0) + 1
        print(f"{len(prompts)} sentences consistent with the engine: " +
              ", ".join(f"{lang} {kind} {n}" for (lang, kind), n in sorted(kinds.items())))
        return 0
    build(prompts)
    return 0


if __name__ == "__main__":
    sys.exit(main())
