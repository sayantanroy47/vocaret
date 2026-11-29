// vocaret_session_flush ("final now"): the utterance in progress ends at the
// audio pushed so far, one FLUSHED answers every call, and the session keeps
// listening in the same generation.
#include "test_util.h"

namespace {

struct Got {
    int kind;
    uint64_t seq;
    uint32_t gen;
    uint32_t utt;
    std::string text;
    std::string transcript;
    uint32_t audio_end;
};

// Polls until `n_flushed` FLUSHED events were seen (or the timeout).
std::vector<Got> until_flushed(vocaret_session *s, int n_flushed = 1, double timeout_ms = 15000) {
    std::vector<Got> out;
    const double t_end = t::now_ms() + timeout_ms;
    int seen = 0;
    while (seen < n_flushed && t::now_ms() < t_end) {
        vocaret_event *e = nullptr;
        if (vocaret_session_poll(s, 50, &e) != VOCARET_OK) break;
        if (!e) continue;
        out.push_back({e->kind, e->sequence, e->generation, e->utterance_id, e->text ? e->text : "",
                       e->transcript ? e->transcript : "", e->audio_end_ms});
        if (e->kind == VOCARET_EVENT_FLUSHED) ++seen;
        vocaret_event_free(e);
    }
    return out;
}

int count(const std::vector<Got> &evs, int kind) {
    int n = 0;
    for (const auto &e : evs) n += e.kind == kind;
    return n;
}

// Index of the n-th (0-based) event of a kind, or evs.size().
size_t nth(const std::vector<Got> &evs, int kind, int n = 0) {
    for (size_t i = 0; i < evs.size(); ++i)
        if (evs[i].kind == kind && n-- == 0) return i;
    return evs.size();
}

void check_sequence(const std::vector<Got> &evs) {
    for (size_t i = 1; i < evs.size(); ++i) CHECK(evs[i].seq > evs[i - 1].seq);
}

int state_of(vocaret_session *s) {
    vocaret_level lv;
    lv.struct_size = sizeof(lv);
    CHECK_ST(vocaret_session_get_level(s, &lv), VOCARET_OK);
    return lv.state;
}

void test_final_now() {
    // Mid-utterance: the FINAL comes without the endpoint wait (set to 3 s
    // here), then FLUSHED; the session keeps listening in the same generation.
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.endpoint_silence_ms = 3000;
    vocaret_session *s = t::open(eng.e, c);
    t::push_all(s, t::tone(1.0));
    const double t0 = t::now_ms();
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    auto evs = until_flushed(s);
    const double took = t::now_ms() - t0;
    std::printf("final now: FLUSHED %.0f ms after the call (endpoint wait would be 3000 ms)\n", took);
    CHECK(took < 2000);
    check_sequence(evs);
    CHECK_EQ(count(evs, VOCARET_EVENT_SPEECH_START), 1);
    CHECK_EQ(count(evs, VOCARET_EVENT_SPEECH_END), 1);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 1);
    const size_t end = nth(evs, VOCARET_EVENT_SPEECH_END), fin = nth(evs, VOCARET_EVENT_FINAL);
    CHECK(end < fin && fin < nth(evs, VOCARET_EVENT_FLUSHED));
    CHECK(!evs.empty() && evs.back().kind == VOCARET_EVENT_FLUSHED);
    std::string first;
    if (fin < evs.size()) {
        first = evs[fin].text;
        CHECK(!first.empty());
        CHECK_EQ(evs[fin].utt, 1u);
        CHECK(evs[fin].audio_end >= 900 && evs[fin].audio_end <= 1100); // all of the second that was pushed
    }
    CHECK_EQ(state_of(s), VOCARET_STATE_LISTENING);

    // More speech: utterance 2 of the same generation, the transcript goes on.
    t::push_all(s, t::tone(1.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    check_sequence(evs);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
    const size_t fin2 = nth(evs, VOCARET_EVENT_FINAL);
    if (fin2 < evs.size()) {
        CHECK_EQ(evs[fin2].utt, 2u);
        CHECK_EQ(evs[fin2].gen, 0u);
        CHECK(!evs[fin2].text.empty());
        CHECK(evs[fin2].transcript.size() > first.size() && evs[fin2].transcript.compare(0, first.size(), first) == 0);
    }
    // finish still works afterwards and ends the take as usual.
    CHECK_ST(vocaret_session_finish(s), VOCARET_OK);
    auto rest = t::poll_until(s, [](const t::Ev &e) { return e.kind == VOCARET_EVENT_FINISHED; }, 10000);
    CHECK(!rest.empty() && rest.back().kind == VOCARET_EVENT_FINISHED);
    vocaret_session_close(s);
}

void test_trailing_silence() {
    // Flushed during the endpoint wait: the FINAL ends where an endpoint would
    // have ended it (just after the speech), not at the flush.
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.endpoint_silence_ms = 3000;
    vocaret_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(1.0);
    t::append(a, t::silence(1.0));
    t::push_all(s, a);
    t::sleep_ms(300); // a speculative final of the window may be running or done
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    auto evs = until_flushed(s);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
    const size_t fin = nth(evs, VOCARET_EVENT_FINAL);
    if (fin < evs.size()) {
        CHECK(!evs[fin].text.empty());
        CHECK(evs[fin].audio_end >= 900 && evs[fin].audio_end <= 1500);
    }
    CHECK(fin < nth(evs, VOCARET_EVENT_FLUSHED));
    vocaret_session_close(s);
}

void test_nothing_in_progress() {
    // FLUSHED also answers a flush with nothing to end: on a fresh session,
    // after silence, and after speech too short to start an utterance.
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    vocaret_session *s = t::open(eng.e, c);
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    auto evs = until_flushed(s);
    CHECK_EQ(evs.size(), size_t(1));
    CHECK(!evs.empty() && evs[0].kind == VOCARET_EVENT_FLUSHED);

    t::push_all(s, t::silence(0.7));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    CHECK_EQ(evs.size(), size_t(1));

    t::push_all(s, t::tone(0.06)); // below min_speech_ms (160)
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 0);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 1);

    // The dropped onset does not leak into what follows.
    t::push_all(s, t::tone(1.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
    const size_t fin = nth(evs, VOCARET_EVENT_FINAL);
    if (fin < evs.size()) CHECK_EQ(evs[fin].utt, 1u);
    vocaret_session_close(s);
}

void test_back_to_back() {
    // Audio pushed right after a flush is a new utterance, never part of the
    // one that was ended, also while that one is still being decoded; each
    // FLUSHED comes after the FINAL of its own audio.
    t::Engine eng;
    eng.load("m", "fake:delay=300:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.endpoint_silence_ms = 3000;
    vocaret_session *s = t::open(eng.e, c);
    t::push_all(s, t::tone(1.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    t::push_all(s, t::tone(1.0, 330.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    auto evs = until_flushed(s, 2);
    check_sequence(evs);
    CHECK_EQ(count(evs, VOCARET_EVENT_SPEECH_START), 2);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 2);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 2);
    const size_t f1 = nth(evs, VOCARET_EVENT_FINAL, 0), f2 = nth(evs, VOCARET_EVENT_FINAL, 1);
    CHECK(f1 < nth(evs, VOCARET_EVENT_FLUSHED, 0));
    CHECK(f2 < nth(evs, VOCARET_EVENT_FLUSHED, 1));
    if (f2 < evs.size()) {
        CHECK_EQ(evs[f1].utt, 1u);
        CHECK_EQ(evs[f2].utt, 2u);
        CHECK(evs[f1].audio_end <= 1100); // utterance 1 holds the first second only
        CHECK(!evs[f1].text.empty() && !evs[f2].text.empty());
    }
    vocaret_session_close(s);
}

void test_push_to_talk() {
    // VAD off: everything pushed is the utterance, flush ends it.
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.vad_mode = VOCARET_VAD_OFF;
    vocaret_session *s = t::open(eng.e, c);
    for (uint32_t take = 1; take <= 3; ++take) {
        std::vector<float> a = t::silence(0.2);
        t::append(a, t::tone(0.8));
        t::push_all(s, a);
        CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
        auto evs = until_flushed(s);
        CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
        const size_t fin = nth(evs, VOCARET_EVENT_FINAL);
        if (fin < evs.size()) {
            CHECK_EQ(evs[fin].utt, take);
            CHECK(!evs[fin].text.empty());
        }
        CHECK(!evs.empty() && evs.back().kind == VOCARET_EVENT_FLUSHED);
    }
    vocaret_session_close(s);
}

void test_flush_then_finish() {
    // FLUSHED comes before FINISHED, also when the FINAL they both wait for
    // is published by the decode thread after the input is drained.
    t::Engine eng;
    eng.load("m", "fake:delay=400:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.endpoint_silence_ms = 3000;
    vocaret_session *s = t::open(eng.e, c);
    t::push_all(s, t::tone(1.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    CHECK_ST(vocaret_session_finish(s), VOCARET_OK);
    CHECK_ST(vocaret_session_flush(s), VOCARET_ERR_INVALID_STATE); // no audio is accepted any more
    auto evs = t::poll_until(s, [](const t::Ev &e) { return e.kind == VOCARET_EVENT_FINISHED; }, 15000);
    int finals = 0, flushed = 0;
    size_t i_final = evs.size(), i_flushed = evs.size();
    for (size_t i = 0; i < evs.size(); ++i) {
        if (evs[i].kind == VOCARET_EVENT_FINAL) {
            ++finals;
            i_final = i;
        }
        if (evs[i].kind == VOCARET_EVENT_FLUSHED) {
            ++flushed;
            i_flushed = i;
        }
    }
    CHECK_EQ(finals, 1);
    CHECK_EQ(flushed, 1);
    CHECK(i_final < i_flushed);
    CHECK(!evs.empty() && evs.back().kind == VOCARET_EVENT_FINISHED); // FINISHED stays the last event
    CHECK_EQ(state_of(s), VOCARET_STATE_FINISHED);
    vocaret_session_close(s);
}

void test_states_and_limit() {
    CHECK_ST(vocaret_session_flush(nullptr), VOCARET_ERR_INVALID_ARGUMENT);
    t::Engine eng;
    eng.load("m", "fake:delay=1500:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.endpoint_silence_ms = 3000;
    vocaret_session *s = t::open(eng.e, c);
    // 16 unanswered flushes are accepted, the 17th is refused; all 16 are
    // answered once the FINAL they wait for is out.
    t::push_all(s, t::tone(1.0));
    for (int i = 0; i < 16; ++i) CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    CHECK_ST(vocaret_session_flush(s), VOCARET_ERR_OVERRUN);
    auto evs = until_flushed(s, 16);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 16);
    CHECK(nth(evs, VOCARET_EVENT_FINAL) < nth(evs, VOCARET_EVENT_FLUSHED));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    CHECK_EQ(evs.size(), size_t(1));

    // reset discards a pending flush: no FLUSHED of the old generation.
    t::push_all(s, t::tone(1.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    CHECK_ST(vocaret_session_reset(s), VOCARET_OK);
    auto none = t::poll_until(s, [](const t::Ev &) { return false; }, 400);
    CHECK(none.empty());
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    CHECK_EQ(evs.size(), size_t(1));
    if (!evs.empty()) CHECK_EQ(evs[0].gen, 1u);

    // cancel: refused until reset.
    CHECK_ST(vocaret_session_cancel(s), VOCARET_OK);
    CHECK_ST(vocaret_session_flush(s), VOCARET_ERR_INVALID_STATE);
    CHECK_ST(vocaret_session_reset(s), VOCARET_OK);
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 1);
    vocaret_session_close(s);
}

void test_no_polling() {
    // Ten takes flushed with no polling: the event queue stays within its
    // cap, nothing is lost, and every flush is answered.
    t::Engine eng;
    eng.load("m", "fake:delay=5:");
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.max_queued_events = 8;
    c.endpoint_silence_ms = 3000;
    vocaret_session *s = t::open(eng.e, c);
    for (int i = 0; i < 10; ++i) {
        t::push_all(s, t::tone(0.5, 200.0 + 20 * i));
        CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    }
    // Nothing was polled and the host holds no event, so the live events are
    // the queue (40 would be produced in all) plus at most the three a
    // decode in flight has preallocated. (Counting while draining would
    // race: every poll makes room and the session continues at once.)
    for (int i = 0; i < 30; ++i) {
        CHECK(t::counts().events <= 8 + 3);
        t::sleep_ms(10);
    }
    auto evs = until_flushed(s, 10);
    check_sequence(evs);
    CHECK_EQ(count(evs, VOCARET_EVENT_SPEECH_START), 10);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 10);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 10);
    for (int i = 0; i < 10; ++i) CHECK(nth(evs, VOCARET_EVENT_FINAL, i) < nth(evs, VOCARET_EVENT_FLUSHED, i));
    vocaret_session_close(s);
}

void test_vad_failure() {
    // The Silero VAD can fail while a session runs; the session reports it
    // once and goes on with the energy VAD. Also when it fails in the round
    // that ends an utterance at a flush() point: FLUSHED still answers, speech
    // pushed afterwards is transcribed, and the take finishes.
    if (std::strstr(vocaret_build_info(), "fake-only")) return; // this build has no Silero
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session_config c = t::session_config();
    c.vad_mode = VOCARET_VAD_SILERO;
    c.partials = 0;
    vocaret_session *s = t::open(eng.e, c);
    // Audio that is not a whole number of Silero frames, taken in full by the
    // ingest thread before the flush: the run that fails is then the one for
    // the last, padded frame at the flush point.
    t::push_all(s, t::tone(1.01));
    t::sleep_ms(400);
    vocaret_debug_inject_fault(4, 1);
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    auto evs = until_flushed(s);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 1);
    int errors = count(evs, VOCARET_EVENT_ERROR);

    // The energy VAD takes a tone for speech.
    t::push_all(s, t::tone(1.0, 330.0));
    CHECK_ST(vocaret_session_flush(s), VOCARET_OK);
    evs = until_flushed(s);
    vocaret_debug_inject_fault(4, 0);
    errors += count(evs, VOCARET_EVENT_ERROR);
    CHECK_EQ(errors, 1);
    CHECK_EQ(count(evs, VOCARET_EVENT_FLUSHED), 1);
    CHECK_EQ(count(evs, VOCARET_EVENT_FINAL), 1);
    const size_t fin = nth(evs, VOCARET_EVENT_FINAL);
    if (fin < evs.size()) CHECK(evs[fin].audio_end >= 1900); // on the take's clock, after the first second

    CHECK_ST(vocaret_session_finish(s), VOCARET_OK);
    auto rest = t::poll_until(s, [](const t::Ev &e) { return e.kind == VOCARET_EVENT_FINISHED; }, 15000);
    CHECK(!rest.empty() && rest.back().kind == VOCARET_EVENT_FINISHED);
    vocaret_session_close(s);
}

} // namespace

#define RUN(f) (std::fprintf(stderr, "-- %s\n", #f), std::fflush(stderr), f)
int main() {
    RUN(test_final_now());
    RUN(test_trailing_silence());
    RUN(test_nothing_in_progress());
    RUN(test_back_to_back());
    RUN(test_push_to_talk());
    RUN(test_flush_then_finish());
    RUN(test_states_and_limit());
    RUN(test_no_polling());
    RUN(test_vad_failure());
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.events, 0);
    CHECK_EQ(c.jobs, 0);
    return t::finish("test_flush");
}
