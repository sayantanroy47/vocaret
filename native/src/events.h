// vocaret_event objects: one malloc block each (event + words + strings), so
// they are standalone and freeable from any thread at any time.
#pragma once

#include "vocaret.h"
#include "text.h"

#include <memory>
#include <string>
#include <vector>

namespace vocaret {

struct EventSpec {
    int kind = 0;
    uint32_t utterance_id = 0;
    std::string text;
    uint32_t stable_bytes = 0;
    std::vector<Word> words;     // session-clock times; only for FINAL with word_details
    bool with_words = false;
    std::string language;
    float language_confidence = 0;
    float confidence = 0;
    uint32_t audio_start_ms = 0;
    uint32_t audio_end_ms = 0;
    uint32_t decode_ms = 0;
    uint32_t latency_ms = 0;
    uint32_t dropped_ms = 0;
    int status = VOCARET_OK;
    std::string message;
    bool has_verbatim = false;   // else verbatim_text = text
    std::string verbatim_text;
    uint32_t join = 0;
    std::string transcript;
    uint32_t transcript_stable = 0;
    uint32_t command = 0;
    std::string command_target, command_replacement, command_said;
};

vocaret_event *make_event(const EventSpec &spec, uint64_t sequence, uint32_t generation);
void free_event(vocaret_event *ev);

struct EventDeleter {
    void operator()(vocaret_event *ev) const { free_event(ev); }
};
using EventPtr = std::unique_ptr<vocaret_event, EventDeleter>;

} // namespace vocaret
