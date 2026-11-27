// Language of a transcript from its words, for backends that cannot identify
// the language from audio (Parakeet). A function-word count, restricted to
// the session's allow-list: cheap, and reliable for the en/de case it was
// built for once a sentence has a few words.
#pragma once

#include "text.h"

#include <string>
#include <vector>

namespace parlance {

struct LanguageGuess {
    bool decided = false; // false: too few or ambiguous cues
    std::string lang;
    float confidence = 0; // a text estimate: 0.5 .. 0.9
};

LanguageGuess guess_language(const std::vector<Word> &words, const std::vector<std::string> &allowed);

} // namespace parlance
