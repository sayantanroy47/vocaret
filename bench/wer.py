"""Scoring helpers for the STT benchmark (stdlib only).

Normalisation (both reference and hypothesis, same function):
  NFKC -> lowercase -> optional ss-folding (only with fold_sz=True) ->
  every character that is not a letter, digit, combining mark or whitespace
  becomes a space -> whitespace collapsed. Umlauts and ß are kept as-is.

  Note: punctuation inside identifiers (parse_config, feature/login-refactor)
  therefore splits into words on BOTH sides, so it is consistent but not
  "one token". Whisper writing digits where references spell numbers out
  (e.g. "60" vs "sechzig") inflates WER slightly and equally for every model.

WER = (S + D + I) / N_ref words, via Levenshtein distance over word tokens.
CER = same over characters of the normalised text with spaces removed.

CLI:
  python bench/wer.py --ref a.txt --hyp b.txt [--fold-sz] [--vocab terms.txt] [--json]
  python bench/wer.py --selftest
"""
import argparse, json, sys, unicodedata

def normalize(text, fold_sz=False):
    text = unicodedata.normalize("NFKC", text).lower()
    if fold_sz:
        text = text.replace("ß", "ss")
    out = []
    for ch in text:
        cat = unicodedata.category(ch)
        if ch.isspace() or cat[0] in "LN" or cat == "Mn" or cat == "Mc":
            out.append(ch)
        else:
            out.append(" ")
    return " ".join("".join(out).split())


def _edit_counts(ref, hyp):
    """Levenshtein distance with substitution/deletion/insertion counts."""
    n, m = len(ref), len(hyp)
    if n == 0:
        return m, 0, 0, m  # (dist, S, D, I): reference empty, all hyp words inserted
    prev = [(j, 0, 0, j) for j in range(m + 1)]  # (cost, S, D, I)
    for i in range(1, n + 1):
        cur = [(i, 0, i, 0)]  # all deletions
        for j in range(1, m + 1):
            if ref[i - 1] == hyp[j - 1]:
                c, s, d, ins = prev[j - 1]
                cand_match = (c, s, d, ins)
            else:
                c, s, d, ins = prev[j - 1]
                cand_match = (c + 1, s + 1, d, ins)
            c, s, d, ins = prev[j]
            cand_del = (c + 1, s, d + 1, ins)
            c, s, d, ins = cur[j - 1]
            cand_ins = (c + 1, s, d, ins + 1)
            cur.append(min(cand_match, cand_del, cand_ins, key=lambda x: x[0]))
        prev = cur
    cost, s, d, ins = prev[m]
    return cost, s, d, ins


def _rate(errors, ref_len, hyp_len):
    if ref_len == 0:
        return 0.0 if hyp_len == 0 else 1.0
    return errors / ref_len


def score(ref_text, hyp_text, fold_sz=False):
    """Return dict with wer, cer and error counts for one utterance pair."""
    r = normalize(ref_text, fold_sz).split()
    h = normalize(hyp_text, fold_sz).split()
    dist, s, d, i = _edit_counts(r, h)
    rc = list("".join(r))
    hc = list("".join(h))
    cdist, _, _, _ = _edit_counts(rc, hc)
    return {
        "wer": _rate(dist, len(r), len(h)),
        "cer": _rate(cdist, len(rc), len(hc)),
        "ref_words": len(r), "hyp_words": len(h),
        "errors": dist, "sub": s, "del": d, "ins": i,
        "char_errors": cdist, "ref_chars": len(rc),
    }


def wer(ref_text, hyp_text, fold_sz=False):
    return score(ref_text, hyp_text, fold_sz)["wer"]


def cer(ref_text, hyp_text, fold_sz=False):
    return score(ref_text, hyp_text, fold_sz)["cer"]


def term_hits(reference_terms, hypothesis, fold_sz=False):
    """(hits, total) for reference terms found in the hypothesis (case-insensitive,
    word-boundary exact match after the WER normalisation)."""
    terms = [normalize(t, fold_sz) for t in reference_terms if t and t.strip()]
    hyp = " " + normalize(hypothesis, fold_sz) + " "
    hit = sum(1 for t in terms if (" " + t + " ") in hyp)
    return hit, len(terms)


def term_recall(reference_terms, hypothesis, fold_sz=False):
    """Fraction of reference terms found in the hypothesis; None if there are no terms."""
    hit, total = term_hits(reference_terms, hypothesis, fold_sz)
    return None if total == 0 else hit / total


def _selftest():
    def ok(cond, msg):
        if not cond:
            raise AssertionError(msg)
    # normalisation keeps umlauts and ß, strips punctuation, lowercases
    ok(normalize("Schöne Grüße, Straße!") == "schöne grüße straße", "umlaut/ß keep")
    ok(normalize("Straße", fold_sz=True) == "strasse", "ss fold")
    ok(normalize("Pull-Request: OK.") == "pull request ok", "punct")
    ok(normalize("  a\t b\n") == "a b", "whitespace")
    ok(normalize("ＡＢＣ") == "abc", "NFKC")
    # WER basics
    ok(abs(wer("a b c", "a b c")) < 1e-12, "identical")
    ok(abs(wer("a b c", "a x c") - 1 / 3) < 1e-12, "one substitution")
    ok(abs(wer("a b c", "a c") - 1 / 3) < 1e-12, "one deletion")
    ok(abs(wer("a b", "a b c d") - 1.0) < 1e-12, "two insertions over 2 ref words")
    ok(abs(wer("Hallo, Welt.", "hallo welt") ) < 1e-12, "case and punctuation ignored")
    ok(abs(wer("", "") ) == 0.0 and wer("", "x") == 1.0, "empty reference")
    ok(score("a b c", "a x c")["sub"] == 1, "sub count")
    # CER
    ok(abs(cer("abc", "abd") - 1 / 3) < 1e-12, "cer one char")
    ok(abs(cer("ab cd", "abcd")) < 1e-12, "cer ignores spaces")
    # German number mismatch is counted as an error (documented behaviour)
    ok(wer("sechzig Sekunden", "60 Sekunden") == 0.5, "digits vs words")
    # term recall
    ok(term_recall(["Pull Request", "Kubernetes"], "den pull request in kubernetes") == 1.0, "term recall ci")
    ok(term_recall(["Pull Request", "Kubernetes"], "pull requests in kubernetes") == 0.5, "term recall boundary")
    ok(term_recall(["parse_config"], "bitte parse_config aufrufen") == 1.0, "identifier")
    ok(term_recall(["Redis"], "reddis") == 0.0, "no fuzzy")
    ok(term_recall([], "x") is None, "no terms")
    ok(term_recall(["OAuth"], "o auth flow") == 0.0, "split term not matched")
    ok(term_recall(["Straße"], "die straße") == 1.0, "ß term")
    print("selftest OK")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--ref")
    p.add_argument("--hyp")
    p.add_argument("--fold-sz", action="store_true", help="fold ß to ss before scoring (optional mode)")
    p.add_argument("--vocab", help="file with one term per line; adds term_recall")
    p.add_argument("--json", action="store_true")
    p.add_argument("--selftest", action="store_true")
    a = p.parse_args(argv)
    if a.selftest:
        _selftest()
        return 0
    if not a.ref or not a.hyp:
        p.error("--ref and --hyp are required (or use --selftest)")
    with open(a.ref, encoding="utf-8") as f:
        ref = f.read()
    with open(a.hyp, encoding="utf-8") as f:
        hyp = f.read()
    res = score(ref, hyp, a.fold_sz)
    if a.vocab:
        with open(a.vocab, encoding="utf-8") as f:
            terms = [l.strip() for l in f if l.strip()]
        res["term_recall"] = term_recall(terms, hyp, a.fold_sz)
    if a.json:
        print(json.dumps(res, ensure_ascii=False))
    else:
        for k, v in res.items():
            print(f"{k}: {v:.4f}" if isinstance(v, float) else f"{k}: {v}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
