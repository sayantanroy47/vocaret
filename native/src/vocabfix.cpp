#include "vocabfix.h"

#include "parlance.h"

#include <algorithm>
#include <cstring>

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

double similarity(const std::string &a, const std::string &b) {
    const size_t lmax = std::max(a.size(), b.size());
    return lmax ? 1.0 - double(edit_distance(a, b)) / double(lmax) : 1.0;
}

std::string replace_all(const std::string &s, const char *from, const char *to) {
    std::string out;
    const size_t n = std::strlen(from);
    for (size_t i = 0; i < s.size();) {
        if (s.compare(i, n, from) == 0) {
            out += to;
            i += n;
        } else {
            out += s[i++];
        }
    }
    return out;
}

// Compact sound key in the spirit of Metaphone, tuned for ASR confusions:
// voiced/voiceless pairs collapse (d/t, b/p, g/k, v/f, z/s) and non-initial
// vowels vanish, so "readies" ~ "Redis", "post grace" ~ "Postgres".
std::string phonetic_key(const std::string &in) {
    std::string s;
    for (unsigned char c : in) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) s += static_cast<char>(c);
        else if (c >= 'A' && c <= 'Z') s += static_cast<char>(c + 32);
    }
    if (s.empty()) return s;
    auto starts = [&](const char *p) { return s.compare(0, std::strlen(p), p) == 0; };
    if (starts("kn") || starts("gn") || starts("pn") || starts("ps")) s.erase(0, 1);
    if (starts("wr")) s.replace(0, 2, "r");
    else if (starts("wh")) s.replace(0, 2, "w");
    if (!s.empty() && s[0] == 'x') s[0] = 's';
    s = replace_all(s, "x", "ks");
    s = replace_all(s, "sch", "SK");
    s = replace_all(s, "tch", "X");
    s = replace_all(s, "ch", "X");
    s = replace_all(s, "sh", "X");
    {
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == 't' && i + 2 < s.size() && s[i + 1] == 'i' && (s[i + 2] == 'a' || s[i + 2] == 'o')) {
                o += 'X';
                ++i;
            } else {
                o += s[i];
            }
        }
        s = o;
    }
    s = replace_all(s, "th", "0");
    s = replace_all(s, "ph", "F");
    s = replace_all(s, "ck", "K");
    s = replace_all(s, "dg", "J");
    {
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            if (i > 0 && s[i] == 'g' && i + 1 < s.size() && s[i + 1] == 'h') {
                ++i;
                continue;
            }
            o += s[i];
        }
        s = o;
    }
    for (size_t i = 0; i + 1 < s.size(); ++i)
        if (s[i] == 'c' && (s[i + 1] == 'e' || s[i + 1] == 'i' || s[i + 1] == 'y')) s[i] = 'S';
    for (char &c : s) {
        switch (c) {
        case 'c': case 'q': case 'k': case 'g': c = 'K'; break;
        case 'z': case 's': c = 'S'; break;
        case 'v': case 'f': c = 'F'; break;
        case 'd': case 't': c = 'T'; break;
        case 'b': case 'p': c = 'P'; break;
        case 'j': c = 'J'; break;
        case 'l': c = 'L'; break;
        case 'm': c = 'M'; break;
        case 'n': c = 'N'; break;
        case 'r': c = 'R'; break;
        default: break;
        }
    }
    auto vowel = [](char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u'; };
    {
        // h, w and y only count before a vowel
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            const char c = s[i];
            if ((c == 'h' || c == 'w' || c == 'y') && !(i + 1 < s.size() && vowel(s[i + 1]))) continue;
            o += c;
        }
        s = o;
    }
    std::string out;
    if (!s.empty() && (vowel(s[0]) || s[0] == 'y')) out = "A";
    for (char c : s)
        if (!(vowel(c) || c == 'y' || c == 'h' || c == 'w'))
            out += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
    std::string r;
    for (char c : out)
        if (r.empty() || r.back() != c) r += c;
    return r;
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
    std::string surface;         // lower-case ASCII, no spaces: set for terms whose key lost a '+' or '#'
    std::string key;             // normalised, no spaces
    std::string phon;            // phonetic_key(key)
    std::vector<std::string> parts;
    std::string first, last;     // normalised first/last part
};

// Trailing punctuation of a recognised word ("Dockerfiler," -> ","), closing
// brackets and quotes included ("(postgres)." -> ").").
std::string trailing_punct(const std::string &w) {
    size_t e = w.size();
    while (e > 0) {
        const char c = w[e - 1];
        if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':' || c == ')' || c == ']' ||
            c == '}' || c == '"' || c == '\'')
            --e;
        else break;
    }
    return w.substr(e);
}

// Opening brackets and quotes before a recognised word ("(postgres" -> "(").
std::string leading_punct(const std::string &w) {
    size_t b = 0;
    while (b < w.size() && (w[b] == '(' || w[b] == '[' || w[b] == '{' || w[b] == '"' || w[b] == '\'')) ++b;
    return b < w.size() ? w.substr(0, b) : std::string();
}

// Lower-case ASCII without spaces: "C++" -> "c++".
std::string ascii_surface(const std::string &s) {
    std::string out;
    for (const char c : s) {
        if (c == ' ') continue;
        out += (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
    }
    return out;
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
            if (t.first.empty()) t.first = w.norm;
            t.last = w.norm;
        }
        t.phon = phonetic_key(t.key);
        // "C++" and "C#" normalise to "c": such a term matches only where the
        // text has the symbols too, or every "C" would become "C++".
        if (v.find_first_of("+#") != std::string::npos) t.surface = ascii_surface(v);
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
            const std::string cand_phon = phonetic_key(cand);
            const std::string &first = words[i].norm;
            for (const auto &t : terms) {
                // A window never starts or ends on a function word the term does
                // not have: "the light was red is" must not become "Redis".
                if (n >= 2 && ((is_function_word_en(first) && first != t.first) ||
                               (is_function_word_en(w.norm) && w.norm != t.last)))
                    continue;
                if (!t.surface.empty()) {
                    std::string said;
                    for (size_t q = 0; q < n; ++q) said += words[i + q].text;
                    said = ascii_surface(said);
                    const std::string lp = leading_punct(said), tp = trailing_punct(said);
                    if (said.size() < lp.size() + tp.size() ||
                        said.substr(lp.size(), said.size() - lp.size() - tp.size()) != t.surface)
                        continue;
                }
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
                // Spelling and sound together for words the model was unsure of
                // ("readies" -> Redis); spelling alone for confident ones.
                const double psim = t.phon.size() >= 2 ? similarity(cand_phon, t.phon) : sim;
                double score = conf >= 0.85f ? sim : std::max(sim, (sim + psim) / 2);
                // An unknown word split into ordinary ones that sound exactly like
                // the term ("post grace" -> Postgres): accents and missing
                // vocabulary do this even when the model is confident.
                const bool merge = n >= 2 && psim == 1.0 && sim >= 0.6 && t.key.size() >= 5 && t.phon.size() >= 3;
                if (merge) score = std::max(score, threshold_for(conf));
                if (score >= threshold_for(conf) && score > best_sim) {
                    best = &t;
                    best_n = n;
                    best_sim = score;
                }
            }
        }
        if (!best) continue;
        // Already the term, spelled as the user wrote it: just flag it.
        std::string current;
        for (size_t k = 0; k < best_n; ++k) current += (k ? " " : "") + words[i + k].text;
        // Punctuation around the heard words stays: "(postgres)." -> "(Postgres).".
        // A term that itself ends in such a character ("C++") keeps only what
        // follows the term in the text.
        std::string punct = trailing_punct(words[i + best_n - 1].text);
        const std::string own = trailing_punct(best->text);
        if (!own.empty() && punct.size() >= own.size() && punct.compare(0, own.size(), own) == 0)
            punct.erase(0, own.size());
        const std::string lead = leading_punct(words[i].text);
        std::vector<Word> repl;
        const int32_t t0 = words[i].t0_ms, t1 = words[i + best_n - 1].t1_ms;
        float conf = 0;
        for (size_t k = 0; k < best_n; ++k) conf += words[i + k].conf;
        conf /= float(best_n);
        const size_t np = best->parts.size();
        for (size_t k = 0; k < np; ++k) {
            Word w;
            w.text = (k == 0 ? lead : std::string()) + best->parts[k] + (k + 1 == np ? punct : std::string());
            w.sep = k == 0 ? words[i].sep : " ";
            w.t0_ms = t0 >= 0 && t1 >= t0 ? t0 + int32_t((t1 - t0) * int64_t(k) / int64_t(np)) : -1;
            w.t1_ms = t0 >= 0 && t1 >= t0 ? t0 + int32_t((t1 - t0) * int64_t(k + 1) / int64_t(np)) : -1;
            w.conf = conf;
            w.seg = words[i].seg;
            w.flags = words[i].flags | PARLANCE_WORD_FLAG_VOCABULARY;
            repl.push_back(std::move(w));
        }
        fill_norms(repl);
        const bool changed = current != lead + best->text + punct;
        if (changed) {
            std::string heard = current.substr(0, current.size() - std::min(current.size(), punct.size()));
            if (heard.size() >= lead.size()) heard.erase(0, lead.size());
            repl.front().original = heard;
        }
        words.erase(words.begin() + static_cast<std::ptrdiff_t>(i),
                    words.begin() + static_cast<std::ptrdiff_t>(i + best_n));
        words.insert(words.begin() + static_cast<std::ptrdiff_t>(i), repl.begin(), repl.end());
        if (changed) ++replaced;
        i += np - 1;
    }
    return replaced;
}

} // namespace parlance
