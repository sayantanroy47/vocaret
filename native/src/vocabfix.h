// Post-hoc vocabulary correction for backends without a prompt (Parakeet):
// word n-grams of a hypothesis that are spelled close to a vocabulary term
// are replaced by the term, with a threshold that tightens the more
// confident the recognised words are. Replaced words get
// PARLANCE_WORD_FLAG_VOCABULARY.
#pragma once

#include "text.h"

#include <string>
#include <vector>

namespace parlance {

// Returns the number of replacements made.
int correct_vocabulary(std::vector<Word> &words, const std::vector<std::string> &vocab);

} // namespace parlance
