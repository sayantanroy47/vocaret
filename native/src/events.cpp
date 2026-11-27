#include "events.h"

#include "common.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace parlance {

namespace {
inline size_t align8(size_t n) { return (n + 7) & ~size_t(7); }
} // namespace

parlance_event *make_event(const EventSpec &spec, uint64_t sequence, uint32_t generation) {
    const size_t n_words = spec.with_words ? spec.words.size() : 0;
    size_t size = align8(sizeof(parlance_event));
    const size_t words_off = size;
    size += align8(n_words * sizeof(parlance_word));
    const size_t strings_off = size;
    size += spec.text.size() + 1 + spec.message.size() + 1;
    size += (spec.has_verbatim ? spec.verbatim_text.size() + 1 : 0) + spec.transcript.size() + 1;
    for (size_t i = 0; i < n_words; ++i) size += spec.words[i].text.size() + 1;

    void *mem = std::malloc(size);
    if (!mem) throw std::bad_alloc();
    std::memset(mem, 0, size);
    char *base = static_cast<char *>(mem);
    auto *ev = reinterpret_cast<parlance_event *>(base);
    auto *words = reinterpret_cast<parlance_word *>(base + words_off);
    char *str = base + strings_off;

    auto put = [&](const std::string &s) {
        char *p = str;
        std::memcpy(p, s.data(), s.size());
        p[s.size()] = '\0';
        str += s.size() + 1;
        return p;
    };

    ev->struct_size = static_cast<uint32_t>(sizeof(parlance_event));
    ev->kind = spec.kind;
    ev->sequence = sequence;
    ev->generation = generation;
    ev->utterance_id = spec.utterance_id;
    ev->text = put(spec.text);
    ev->stable_bytes = spec.stable_bytes;
    ev->message = put(spec.message);
    ev->word_count = static_cast<uint32_t>(n_words);
    ev->words = n_words ? words : nullptr;
    for (size_t i = 0; i < n_words; ++i) {
        const Word &w = spec.words[i];
        words[i].text = put(w.text);
        words[i].start_ms = w.t0_ms < 0 ? 0u : static_cast<uint32_t>(w.t0_ms);
        words[i].end_ms = w.t1_ms < 0 ? words[i].start_ms : static_cast<uint32_t>(w.t1_ms);
        words[i].confidence = w.conf;
        words[i].flags = w.flags;
    }
    std::snprintf(ev->language, sizeof(ev->language), "%s", spec.language.c_str());
    ev->language_confidence = spec.language_confidence;
    ev->confidence = spec.confidence;
    ev->audio_start_ms = spec.audio_start_ms;
    ev->audio_end_ms = spec.audio_end_ms;
    ev->decode_ms = spec.decode_ms;
    ev->latency_ms = spec.latency_ms;
    ev->dropped_ms = spec.dropped_ms;
    ev->status = spec.status;
    ev->verbatim_text = spec.has_verbatim ? put(spec.verbatim_text) : ev->text;
    ev->join = spec.join;
    ev->transcript = put(spec.transcript);
    ev->transcript_stable_bytes = std::min<uint32_t>(spec.transcript_stable, static_cast<uint32_t>(spec.transcript.size()));
    live_counters().events++;
    return ev;
}

void free_event(parlance_event *ev) {
    if (!ev) return;
    live_counters().events--;
    std::free(ev);
}

} // namespace parlance
