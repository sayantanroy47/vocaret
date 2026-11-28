// Cleanup ("polish") stage: rule-based, language-aware (English, German)
// edits of a decoded utterance's words. Runs on every FINAL and, with the
// word-local rules only, on PARTIALs.
//
//   fillers          uh, um, erm, hmm, mhm; äh, ähm, öh, öhm, hm (whole words;
//                    "um" and "er" only in English: German um/er are words)
//   repeats          stutters and restarts ("I I think", "we should we should
//                    go", "der der"); intentional doubles ("very very", "nein
//                    nein") are kept, and so is anything ambiguous
//   self-correction  "X, no wait, Y" / "X, ich meine Y" -> "Y"; weak cues
//                    ("sorry", "I mean", "actually") only with a pause and a
//                    parallel repair ("30 seconds, sorry, 60 seconds")
//   spoken symbols   "src slash app dot tsx" -> "src/app.tsx", "dash dash
//                    watch" -> "--watch", "dash m" -> "-m"
//   commands         a last sentence that is a voice command ("Replace X with
//                    Y.", "Make that a list.", "Send it.") is reported, not
//                    dictated; "new line" / "new paragraph" / "bullet point"
//                    between sentences become line breaks and list items
//   spoken punct.    (opt-in) "comma", "new line"; "Komma", "neue Zeile"
//   numbers          (opt-in) number words to digits, "percent" -> "%"
//   hygiene          punctuation of removed words moved or dropped, no doubled
//                    punctuation, capital at a sentence start that a removal
//                    exposed. Nothing is ever lower-cased (German nouns, names).
//
// Removed words are not deleted: they come back in `all` (time order) with
// PARLANCE_WORD_FLAG_REMOVED so a UI can restore them.
#pragma once

#include "text.h"

#include <cstdint>
#include <string>
#include <vector>

namespace parlance {

// Same values as PARLANCE_CLEANUP_* in parlance.h.
constexpr uint32_t kCleanFillers = 0x1;
constexpr uint32_t kCleanRepeats = 0x2;
constexpr uint32_t kCleanHygiene = 0x4;
constexpr uint32_t kCleanSelfCorrection = 0x8;
constexpr uint32_t kCleanSpokenPunctuation = 0x10;
constexpr uint32_t kCleanNumbers = 0x20;
constexpr uint32_t kCleanSpokenSymbols = 0x40;
constexpr uint32_t kCleanCommands = 0x80;
constexpr uint32_t kCleanDefault =
    kCleanFillers | kCleanRepeats | kCleanHygiene | kCleanSelfCorrection | kCleanSpokenSymbols | kCleanCommands;
// Rules whose decisions depend only on a word and its neighbours already
// seen: safe for PARTIALs (their stable prefix never retracts).
constexpr uint32_t kCleanPartialSafe = kCleanFillers | kCleanHygiene;

struct CleanupResult {
    std::vector<Word> kept; // the cleaned words (join_words gives the text)
    std::vector<Word> all;  // every input word in order; removed ones flagged
    bool changed = false;
    // Voice command spoken as the last sentence (PARLANCE_COMMAND_*), its
    // words removed from `kept`.
    uint32_t command = 0;
    std::string command_target, command_replacement, command_said;
};

// lang: ISO-639-1 of the utterance ("en", "de"; anything else gets only the
// language-neutral rules).
CleanupResult cleanup_words(const std::vector<Word> &words, uint32_t mask, const std::string &lang);

// True when the words open with a correction cue that can repair text said
// before them ("No wait, actually Postgres."): the session then re-runs the
// previous FINAL and this one together.
bool starts_with_correction(const std::vector<Word> &words, const std::string &lang);

// Convenience for tests: split, clean, join.
std::string cleanup_text(const std::string &text, uint32_t mask, const std::string &lang);

} // namespace parlance
