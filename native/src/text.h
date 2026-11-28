// Words, normalisation and segmentation shared by the stabiliser, the
// hallucination guard and word details.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace parlance {

struct Word {
    std::string text;   // surface form, no surrounding whitespace
    std::string sep;    // separator before this word in the joined text (" " or "")
    int32_t t0_ms = -1; // utterance-relative times, -1 when unknown
    int32_t t1_ms = -1;
    float conf = 1.0f;  // 0..1
    int seg = 0;        // backend segment index (pause boundaries)
    uint32_t flags = 0; // PARLANCE_WORD_FLAG_*
    std::string norm;   // normalised form for comparisons
    std::string original; // what was heard here before a stage rewrote it ("" = unchanged)
};

// Lower-cases (ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic) and strips
// punctuation/symbols. "Hello," -> "hello", "Amara.org" -> "amaraorg".
std::string normalize_text(const std::string &s);
inline bool same_word(const Word &a, const Word &b) { return a.norm == b.norm; }

// True for CJK ideographs, kana and Hangul syllables (scripts written
// without spaces; each such code point is treated as its own word).
bool is_cjk(uint32_t cp);
bool is_space_cp(uint32_t cp);

// Splits text into words: whitespace separates words, punctuation stays
// attached, each CJK code point is a word with an empty separator.
std::vector<Word> split_words(const std::string &text);

// Joins words with their separators (the first separator is dropped). The
// separator between two words depends only on that pair, so joining a prefix
// yields a byte prefix of joining the whole sequence.
std::string join_words(const std::vector<Word> &words, size_t begin = 0, size_t end = SIZE_MAX);
std::string separator_between(const Word &prev, const Word &w);

void fill_norms(std::vector<Word> &words);

// English function words (articles, prepositions, pronouns, auxiliaries) on a
// normalised word: where a spoken repair's head ends, what a spoken symbol or
// a vocabulary term never swallows ("red is" is not "Redis").
bool is_function_word_en(const std::string &norm);

} // namespace parlance
