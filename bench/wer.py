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


# ----------------------------------------------- punctuation and capitals ----
#
# WER ignores both, but a dictated message needs them. They are scored on the
# words the two texts share: the texts are aligned word by word, and for every
# aligned pair of identical words the mark after the word and its first letter
# are compared. A wrong word is a WER error and is left out here.

_END = (".", "?", "!")


def _word_char(ch):
    cat = unicodedata.category(ch)
    return cat[0] in "LN" or cat == "Mn" or cat == "Mc"


def marked_words(text, fold_sz=False):
    """[(word, capitalised, mark)] for every word of `text`, the words being exactly those of
    normalize(). mark: the first of . ? ! , ; : right after the word when the token ends there
    ("3.5" and "U.S" have none inside); ';' is reported as ':'. capitalised: its first letter is
    upper case."""
    text = unicodedata.normalize("NFKC", text)
    out = []
    i, n = 0, len(text)
    while i < n:
        if not _word_char(text[i]):
            i += 1
            continue
        j = i
        while j < n and _word_char(text[j]):
            j += 1
        word = text[i:j]
        k, mark = j, ""
        while k < n and not text[k].isspace() and not _word_char(text[k]):
            if not mark and text[k] in ".?!,;:":
                mark = text[k]
            k += 1
        if k < n and _word_char(text[k]):
            mark = ""  # inside a token: a decimal point, an abbreviation, an identifier
        norm = word.lower()
        if fold_sz:
            norm = norm.replace("ß", "ss")
        first = next((c for c in word if c.isalpha()), "")
        # normalize() can split one run into several words only through lower(); keep them in step
        parts = norm.split() or [norm]
        for p_i, p in enumerate(parts):
            last = p_i == len(parts) - 1
            out.append((p, bool(first) and first.isupper() and p_i == 0, (":" if mark == ";" else mark) if last else ""))
        i = j
    return out


def align(ref, hyp):
    """Levenshtein alignment of two word lists as index pairs (i, j): both set for a kept or
    substituted word, i None for an insertion, j None for a deletion."""
    n, m = len(ref), len(hyp)
    cost = [[0] * (m + 1) for _ in range(n + 1)]
    for i in range(1, n + 1):
        cost[i][0] = i
    for j in range(1, m + 1):
        cost[0][j] = j
    for i in range(1, n + 1):
        ri, row, prev = ref[i - 1], cost[i], cost[i - 1]
        for j in range(1, m + 1):
            row[j] = min(prev[j - 1] + (ri != hyp[j - 1]), prev[j] + 1, row[j - 1] + 1)
    pairs = []
    i, j = n, m
    while i > 0 or j > 0:
        if i > 0 and j > 0 and cost[i][j] == cost[i - 1][j - 1] + (ref[i - 1] != hyp[j - 1]):
            pairs.append((i - 1, j - 1))
            i, j = i - 1, j - 1
        elif i > 0 and cost[i][j] == cost[i - 1][j] + 1:
            pairs.append((i - 1, None))
            i -= 1
        else:
            pairs.append((None, j - 1))
            j -= 1
    pairs.reverse()
    return pairs


PUNCT_KEYS = ("end_tp", "end_fp", "end_fn", "comma_tp", "comma_fp", "comma_fn",
              "mark_tp", "mark_fp", "mark_fn", "cap_tp", "cap_fp", "cap_fn", "pairs")


def punct_caps(ref_text, hyp_text, fold_sz=False):
    """Counts for punctuation and capitalisation over the words both texts share.
      end    a sentence end (. ? !) after the word, whichever of the three
      comma  a comma after the word
      mark   the exact mark (. ? ! , :), a wrong one counting as both a miss and a false alarm
      cap    the word starts with a capital; the first word of the text is left out (it always does)
    Each as _tp/_fp/_fn (reference = truth); `pairs` is the number of shared words."""
    r, h = marked_words(ref_text, fold_sz), marked_words(hyp_text, fold_sz)
    c = dict.fromkeys(PUNCT_KEYS, 0)

    def tally(key, in_ref, in_hyp):
        if in_ref and in_hyp:
            c[key + "_tp"] += 1
        elif in_hyp:
            c[key + "_fp"] += 1
        elif in_ref:
            c[key + "_fn"] += 1

    for i, j in align([w[0] for w in r], [w[0] for w in h]):
        if i is None or j is None or r[i][0] != h[j][0]:
            continue
        c["pairs"] += 1
        rm, hm = r[i][2], h[j][2]
        tally("end", rm in _END, hm in _END)
        tally("comma", rm == ",", hm == ",")
        if rm and rm == hm:
            c["mark_tp"] += 1
        else:
            c["mark_fp"] += int(bool(hm))
            c["mark_fn"] += int(bool(rm))
        if i > 0 or j > 0:
            tally("cap", r[i][1], h[j][1])
    return c


def f1(tp, fp, fn):
    """F1 from counts; None when there is nothing to find and nothing was claimed."""
    return None if tp + fp + fn == 0 else 2 * tp / (2 * tp + fp + fn)


# ------------------------------------------------------------ uncertainty ----
#
# A WER over a few hundred words moves by a point when a handful of words
# change. These give the interval that resampling the files produces, so two
# results can be told apart from noise.

def _percentiles(vals):
    vals = sorted(vals)
    return vals[int(0.025 * (len(vals) - 1))], vals[int(round(0.975 * (len(vals) - 1)))]


def bootstrap_wer(per_file, rounds=2000, seed=20261130):
    """95% interval of the pooled WER when the files are resampled with replacement.
    per_file: [(errors, ref_words)]. None with fewer than two files."""
    import random
    k = len(per_file)
    if k < 2:
        return None
    rng = random.Random(seed)
    vals = []
    for _ in range(rounds):
        e = w = 0
        for _ in range(k):
            a, b = per_file[rng.randrange(k)]
            e += a
            w += b
        if w:
            vals.append(e / w)
    return _percentiles(vals) if vals else None


def bootstrap_delta(per_file, rounds=2000, seed=20261130):
    """Paired comparison of two runs over the same files.
    per_file: [(errors_a, errors_b, ref_words)]. Returns (delta, low, high) for WER_b - WER_a, the
    interval from resampling the files (both runs' results of a file stay together). An interval
    that does not contain 0 is a real difference; None with fewer than two files."""
    import random
    k = len(per_file)
    words = sum(x[2] for x in per_file)
    if k < 2 or not words:
        return None
    delta = (sum(x[1] for x in per_file) - sum(x[0] for x in per_file)) / words
    rng = random.Random(seed)
    vals = []
    for _ in range(rounds):
        d = w = 0
        for _ in range(k):
            a, b, n = per_file[rng.randrange(k)]
            d += b - a
            w += n
        if w:
            vals.append(d / w)
    lo, hi = _percentiles(vals)
    return delta, lo, hi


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
    # words with marks: the same words as normalize(), marks only at a token's end
    for s in ("Hello, world. It's 3.5 m in the U.S. now; fine: yes?", "Pull-Request: OK.", "Schöne Grüße, Straße!"):
        ok(" ".join(w[0] for w in marked_words(s)) == normalize(s), "marked_words matches normalize: " + s)
    mw = marked_words("Hello, world. It's 3.5 m in the U.S. now; fine?")
    ok([w[2] for w in mw] == [",", ".", "", "", "", "", "", "", "", "", ".", ":", "?"], "marks: %r" % [w[2] for w in mw])
    ok([w[1] for w in mw][:3] == [True, False, True], "capitals")
    # alignment
    ok(align(["a", "b", "c"], ["a", "c"]) == [(0, 0), (1, None), (2, 1)], "align deletion")
    ok(align(["a", "c"], ["a", "b", "c"]) == [(0, 0), (None, 1), (1, 2)], "align insertion")
    ok(align([], ["x"]) == [(None, 0)] and align(["x"], []) == [(0, None)], "align empty")
    # punctuation and capitals over shared words
    pc = punct_caps("We ship on Friday. Is that fine, Anna?", "we ship on friday, is that fine Anna?")
    ok(pc["pairs"] == 8, "pairs")
    ok((pc["end_tp"], pc["end_fp"], pc["end_fn"]) == (1, 0, 1), "sentence ends")
    ok((pc["comma_tp"], pc["comma_fp"], pc["comma_fn"]) == (0, 1, 1), "commas")
    ok((pc["mark_tp"], pc["mark_fp"], pc["mark_fn"]) == (1, 1, 2), "exact marks")
    ok((pc["cap_tp"], pc["cap_fp"], pc["cap_fn"]) == (1, 0, 2), "capitals: Friday and Is missed, Anna found")
    same = punct_caps("Yes. No, maybe.", "Yes. No, maybe.")
    ok(f1(same["mark_tp"], same["mark_fp"], same["mark_fn"]) == 1.0 and f1(0, 0, 0) is None, "f1")
    ok(punct_caps("The red car.", "A blue bike.")["pairs"] == 0, "no shared words, nothing scored")
    # intervals
    files = [(1, 10), (0, 10), (3, 10), (0, 10), (2, 10), (0, 10)]
    lo, hi = bootstrap_wer(files)
    ok(lo <= 0.1 <= hi and lo < hi, "bootstrap interval contains the pooled WER")
    ok(bootstrap_wer(files) == (lo, hi) and bootstrap_wer(files[:1]) is None, "bootstrap is repeatable")
    d, dlo, dhi = bootstrap_delta([(2, 1, 10)] * 20)
    ok(abs(d + 0.1) < 1e-12 and dhi < 0, "a consistent gain is outside zero")
    d, dlo, dhi = bootstrap_delta([(2, 1, 10), (1, 2, 10)] * 10)
    ok(d == 0 and dlo <= 0 <= dhi, "a wash contains zero")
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
