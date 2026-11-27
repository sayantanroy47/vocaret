#include "vocabfix.h"

#include "parlance.h"

#include <algorithm>

namespace parlance {

namespace {

constexpr size_t kMaxNgram = 3;
constexpr size_t kMinFuzzyLen = 5; // shorter keys must match exactly

// Levenshtein distance on bytes (keys are short).
size_t edit_distance(const std::string &a, const std::string &b) {
    std::vector<size_t> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) prev[j] = j;
    for (size_t i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= b.size(); ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

// Similarity a recognised n-gram needs, from its mean confidence: a word the
// model was sure of is rarely a misheard term.
double threshold_for(float conf) {
    if (conf >= 0.85f) return 0.92;
    if (conf >= 0.6f) return 0.82;
    return 0.72;
}

struct Term {
    std::string text;            // as given
    std::string key;             // normalised, no spaces
    std::vector<std::string> parts;
};

// Trailing punctuation of a recognised word ("Dockerfiler," -> ",").
std::string trailing_punct(const std::string &w) {
    size_t e = w.size();
    while (e > 0) {
        const char c = w[e - 1];
        if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':') --e;
        else break;
    }
    return w.substr(e);
}

} // namespace

int correct_vocabulary(std::vector<Word> &words, const std::vector<std::string> &vocab) {
    if (words.empty() || vocab.empty()) return 0;
    std::vector<Term> terms;
    for (const auto &v : vocab) {
        Term t;
        t.text = v;
        for (const auto &w : split_words(v)) {
            t.key += w.norm;
            t.parts.push_back(w.text);
        }
        if (!t.key.empty()) terms.push_back(std::move(t));
    }
    int replaced = 0;
    for (size_t i = 0; i < words.size(); ++i) {
        // Best (term, n) starting at word i.
        const Term *best = nullptr;
        size_t best_n = 0;
        double best_sim = 0;
        std::string cand;
        float conf_sum = 0;
        bool already = false;
        for (size_t n = 1; n <= kMaxNgram && i + n <= words.size(); ++n) {
            const Word &w = words[i + n - 1];
            if (w.norm.empty()) break;
            if (w.flags & PARLANCE_WORD_FLAG_VOCABULARY) already = true;
            cand += w.norm;
            conf_sum += w.conf;
            if (already) break;
            const float conf = conf_sum / float(n);
            for (const auto &t : terms) {
                if (cand == t.key) {
                    if (!best || 1.0 > best_sim || (1.0 == best_sim && n < best_n)) {
                        best = &t;
                        best_n = n;
                        best_sim = 1.0;
                    }
                    continue;
                }
                if (t.key.size() < kMinFuzzyLen || cand.size() < kMinFuzzyLen) continue;
                const size_t lmax = std::max(cand.size(), t.key.size());
                const size_t lmin = std::min(cand.size(), t.key.size());
                if (lmax - lmin > lmax / 3) continue;
                const double sim = 1.0 - double(edit_distance(cand, t.key)) / double(lmax);
                if (sim >= threshold_for(conf) && sim > best_sim) {
                    best = &t;
                    best_n = n;
                    best_sim = sim;
                }
            }
        }
        if (!best) continue;
        // Already the term, spelled as the user wrote it: just flag it.
        std::string current;
        for (size_t k = 0; k < best_n; ++k) current += (k ? " " : "") + words[i + k].text;
        const std::string punct = trailing_punct(words[i + best_n - 1].text);
        std::vector<Word> repl;
        const int32_t t0 = words[i].t0_ms, t1 = words[i + best_n - 1].t1_ms;
        float conf = 0;
        for (size_t k = 0; k < best_n; ++k) conf += words[i + k].conf;
        conf /= float(best_n);
        const size_t np = best->parts.size();
        for (size_t k = 0; k < np; ++k) {
            Word w;
            w.text = best->parts[k] + (k + 1 == np ? punct : std::string());
            w.sep = k == 0 ? words[i].sep : " ";
            w.t0_ms = t0 >= 0 && t1 >= t0 ? t0 + int32_t((t1 - t0) * int64_t(k) / int64_t(np)) : -1;
            w.t1_ms = t0 >= 0 && t1 >= t0 ? t0 + int32_t((t1 - t0) * int64_t(k + 1) / int64_t(np)) : -1;
            w.conf = conf;
            w.seg = words[i].seg;
            w.flags = words[i].flags | PARLANCE_WORD_FLAG_VOCABULARY;
            repl.push_back(std::move(w));
        }
        fill_norms(repl);
        const bool changed = current != best->text + punct;
        words.erase(words.begin() + static_cast<std::ptrdiff_t>(i),
                    words.begin() + static_cast<std::ptrdiff_t>(i + best_n));
        words.insert(words.begin() + static_cast<std::ptrdiff_t>(i), repl.begin(), repl.end());
        if (changed) ++replaced;
        i += np - 1;
    }
    return replaced;
}

} // namespace parlance
