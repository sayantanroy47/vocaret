// Hallucination guard data and helpers.
#pragma once

#include "text.h"

#include <string>
#include <vector>

namespace parlance {

enum class HallucinationTier {
    None = 0,
    // Plausible dictation ("Thank you."): dropped only with weak acoustic evidence.
    Weak = 1,
    // Subtitle credits and channel boilerplate nobody dictates: always dropped.
    Strong = 2,
};

// Classifies text that consists solely of known Whisper hallucination lines
// (one or several, e.g. "Thank you. Thank you.").
HallucinationTier classify_hallucination(const std::string &text);

// Detects n-gram repetition loops ("the the the the the", "I'm going to I'm
// going to I'm going to", or any 8+ word run repeated verbatim) and truncates
// the sequence after the first copy. Returns true if something was cut.
bool cut_repetition_loops(std::vector<Word> &words);

// Drops a trailing echo: the last n >= 4 words repeat an earlier run of the
// same hypothesis (normalised; same first word, at most a quarter of the
// others differ) AND are packed implausibly tight
// (more than 8 words per second by their timestamps). Large models with a
// reduced encoder context sometimes "re-read" the start of the window into
// the trailing silence. A genuine spoken repeat has normal timings and stays.
// Returns true if something was dropped.
bool cut_echo_tail(std::vector<Word> &words);

// Drops a trailing run of >= 3 low-confidence words (each < 0.5) packed
// tighter than 8 words per second: text the decoder invented after the
// speech ended ("... zu müssen. und dann kommt es wieder in die nächste
// Minute." with those 9 words in 0.32 s at p 0.03..0.49). Returns true if
// something was dropped.
bool cut_crammed_tail(std::vector<Word> &words);

} // namespace parlance
