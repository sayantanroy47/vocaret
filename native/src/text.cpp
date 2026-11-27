#include "text.h"

#include "common.h"

#include <set>

namespace parlance {

bool is_function_word_en(const std::string &norm) {
    static const std::set<std::string> s = {
        "a",     "an",     "the",   "and",   "or",     "but",   "so",    "to",    "of",    "in",    "on",
        "at",    "for",    "with",  "from",  "by",     "as",    "into",  "onto",  "over",  "under", "about",
        "after", "before", "than",  "then",  "that",   "this",  "these", "those", "is",    "are",   "was",
        "were",  "be",     "been",  "it",    "its",    "we",    "you",   "they",  "i",     "he",    "she",
        "our",   "your",   "their", "my",    "me",     "us",    "them",  "if",    "when",  "while", "because",
        "which", "who",    "whom",  "whose", "not",    "do",    "does",  "did",   "have",  "has",   "had",
        "will",  "would",  "can",   "could", "should", "must",  "am"};
    return s.count(norm) > 0;
}

namespace {

uint32_t fold_case(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 0x80) return c;
    // Latin-1 supplement
    if ((c >= 0xC0 && c <= 0xDE) && c != 0xD7) return c + 32;
    // Latin Extended-A: pairs (even upper, odd lower) except a few ranges.
    if (c >= 0x100 && c <= 0x137) return (c % 2 == 0) ? c + 1 : c;
    if (c >= 0x139 && c <= 0x148) return (c % 2 == 1) ? c + 1 : c;
    if (c >= 0x14A && c <= 0x177) return (c % 2 == 0) ? c + 1 : c;
    if (c == 0x178) return 0xFF;
    if (c >= 0x179 && c <= 0x17E) return (c % 2 == 1) ? c + 1 : c;
    // Greek
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2) return c + 32;
    // Cyrillic
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

bool is_punct(uint32_t c) {
    if (c < 0x80) {
        return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) ||
               (c >= 0x7B && c <= 0x7E);
    }
    if (c >= 0xA1 && c <= 0xBF && c != 0xAA && c != 0xB5 && c != 0xBA) return true; // ¡ « » ¿ · etc.
    if (c == 0xD7 || c == 0xF7) return true;
    if (c >= 0x2000 && c <= 0x206F) return true; // general punctuation (dashes, quotes, ellipsis)
    if (c >= 0x20A0 && c <= 0x20CF) return true; // currency
    if (c >= 0x2190 && c <= 0x2BFF) return true; // arrows, math, symbols
    if (c >= 0x3000 && c <= 0x303F) return true; // CJK punctuation
    if (c >= 0xFF01 && c <= 0xFF0F) return true; // fullwidth punctuation
    if (c >= 0xFF1A && c <= 0xFF20) return true;
    if (c >= 0xFF3B && c <= 0xFF40) return true;
    if (c >= 0xFF5B && c <= 0xFF65) return true;
    if (c == 0x266A || c == 0x266B) return true; // music notes
    return false;
}

} // namespace

bool is_space_cp(uint32_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == 0xA0 ||
           c == 0x3000 || (c >= 0x2000 && c <= 0x200B);
}

bool is_cjk(uint32_t c) {
    return (c >= 0x3040 && c <= 0x30FF) ||   // hiragana, katakana
           (c >= 0x3400 && c <= 0x4DBF) ||   // CJK ext A
           (c >= 0x4E00 && c <= 0x9FFF) ||   // CJK unified
           (c >= 0xAC00 && c <= 0xD7AF) ||   // Hangul syllables
           (c >= 0xF900 && c <= 0xFAFF) ||   // compatibility ideographs
           (c >= 0x20000 && c <= 0x2FFFF);   // ext B..
}

std::string normalize_text(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    bool pending_space = false;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp;
        size_t len = utf8_decode(s, i, &cp);
        i += len;
        if (is_space_cp(cp)) {
            pending_space = !out.empty();
            continue;
        }
        if (is_punct(cp)) continue;
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        utf8_append(out, fold_case(cp));
    }
    return out;
}

void fill_norms(std::vector<Word> &words) {
    for (auto &w : words) w.norm = normalize_text(w.text);
}

std::vector<Word> split_words(const std::string &text) {
    std::vector<Word> words;
    std::string cur;
    std::string sep;
    bool have_sep_space = false;
    auto flush = [&]() {
        if (!cur.empty()) {
            Word w;
            w.text = cur;
            w.sep = words.empty() ? "" : sep;
            words.push_back(std::move(w));
            cur.clear();
        }
    };
    size_t i = 0;
    while (i < text.size()) {
        uint32_t cp;
        size_t len = utf8_decode(text, i, &cp);
        if (is_space_cp(cp)) {
            flush();
            have_sep_space = true;
            i += len;
            continue;
        }
        if (is_cjk(cp)) {
            flush();
            sep = have_sep_space ? " " : "";
            have_sep_space = false;
            cur.assign(text, i, len);
            flush();
            sep = "";
            i += len;
            continue;
        }
        if (cur.empty()) {
            if (!words.empty() && !have_sep_space && is_punct(cp)) {
                // Punctuation directly after a CJK character: attach to it.
                words.back().text.append(text, i, len);
                i += len;
                continue;
            }
            sep = have_sep_space ? " " : (words.empty() ? "" : "");
            have_sep_space = false;
        }
        cur.append(text, i, len);
        i += len;
    }
    flush();
    if (!words.empty()) words.front().sep.clear();
    fill_norms(words);
    return words;
}

namespace {
bool starts_cjk(const std::string &s) {
    if (s.empty()) return false;
    uint32_t cp;
    utf8_decode(s, 0, &cp);
    return is_cjk(cp);
}
bool ends_cjk(const std::string &s) {
    if (s.empty()) return false;
    size_t p = utf8_floor(s, s.size() - 1);
    uint32_t cp;
    utf8_decode(s, p, &cp);
    return is_cjk(cp);
}
} // namespace

std::string separator_between(const Word &prev, const Word &w) {
    if (!w.sep.empty()) return w.sep;
    // A word that started a hypothesis has an empty separator; when it is
    // placed after other words it needs a space unless CJK is involved.
    if (starts_cjk(w.text) || ends_cjk(prev.text)) return "";
    return " ";
}

std::string join_words(const std::vector<Word> &words, size_t begin, size_t end) {
    if (end > words.size()) end = words.size();
    std::string out;
    for (size_t i = begin; i < end; ++i) {
        if (i > begin) out += separator_between(words[i - 1], words[i]);
        out += words[i].text;
    }
    return out;
}

} // namespace parlance
