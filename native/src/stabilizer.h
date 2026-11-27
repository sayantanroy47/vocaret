// Agreement-gated partials on top of a non-streaming recogniser.
//
// Text of a decode window = committed + stable + tail.
//   committed  words moved out of the window (stab_commit; the session keeps
//              phrase commits in UttText instead and leaves this empty)
//   stable     words two consecutive hypotheses agreed on; never retracted
//   tail       the rest of the newest hypothesis
#pragma once

#include "text.h"

#include <cstdint>
#include <string>
#include <vector>

namespace parlance {

struct StabState {
    std::vector<Word> committed;
    std::vector<Word> stable;
    std::vector<Word> tail;      // display tail of the last hypothesis
    std::vector<Word> prev_tail; // tail of the previous hypothesis (for agreement)
    bool have_prev = false;
};

// Returns the words of `hyp` that follow the material already in `stable`.
// `reliable` is false when hyp disagrees with stable badly enough that the
// alignment is a guess (the caller then keeps the previous view).
std::vector<Word> align_after_stable(const std::vector<Word> &stable, const std::vector<Word> &hyp, bool *reliable,
                                     bool *exact_prefix);

// Feeds a new partial hypothesis (window words). When allow_stabilize is
// false (language not yet decided) nothing new becomes stable. Words ending
// after settle_before_ms (utterance-relative; < 0 = no limit) lack right
// context and are not settled yet.
// Returns false if the hypothesis was discarded as unreliable.
bool stab_update_partial(StabState &st, const std::vector<Word> &hyp, bool allow_stabilize,
                         int32_t settle_before_ms = -1);

// Final hypothesis for the window: FINAL = committed + hyp (the final decode
// may correct words that partials had settled). If hyp is empty the partial
// view (stable + tail) is kept.
void stab_apply_final(StabState &st, const std::vector<Word> &hyp);

// Full word sequence and the byte length of its settled prefix.
std::vector<Word> stab_words(const StabState &st);
std::string stab_text(const StabState &st, uint32_t *stable_bytes);

// Moves the first n stable words into committed.
void stab_commit(StabState &st, size_t n);

} // namespace parlance
