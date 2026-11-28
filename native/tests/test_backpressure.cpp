// Non-blocking pushes and bounded memory: queue caps, overrun policies, no
// lost FINALs.
#include "test_util.h"

namespace {

std::vector<float> bursts(int n, double on = 0.6, double off = 0.9) {
    std::vector<float> a;
    for (int i = 0; i < n; ++i) {
        t::append(a, t::tone(on, 200.0 + 20 * i));
        t::append(a, t::silence(off));
    }
    return a;
}

void test_push_never_blocks() {
    t::Engine eng;
    eng.load("m", "fake:delay=1500");
    parlance_session *s = t::open(eng.e, t::session_config());
    std::vector<float> a = bursts(3);
    double worst = 0;
    const size_t chunk = 1600; // 100 ms
    for (size_t p = 0; p < a.size(); p += chunk) {
        const double t0 = t::now_ms();
        parlance_status st = parlance_session_push_audio(s, a.data() + p, std::min(chunk, a.size() - p));
        worst = std::max(worst, t::now_ms() - t0);
        CHECK(st == PARLANCE_OK);
        parlance_level lv;
        lv.struct_size = sizeof(lv);
        const double t1 = t::now_ms();
        CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
        worst = std::max(worst, t::now_ms() - t1);
        t::sleep_ms(25); // 4x real time: decodes (1.5 s each) are always in flight
    }
    std::printf("worst push/get_level wall time with a 1.5 s decode in flight: %.3f ms\n", worst);
    CHECK(worst < 20.0);
    parlance_session_close(s);
}

void test_flood_reject() {
    t::Engine eng;
    eng.load("m", "fake:delay=5");
    parlance_session_config c = t::session_config();
    c.max_queued_events = 8;
    c.max_buffered_audio_ms = 2000;
    c.overrun_policy = PARLANCE_OVERRUN_REJECT;
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    // 20 utterances of audio pushed with no polling.
    std::vector<float> a = bursts(20);
    size_t pos = 0, overruns = 0;
    const size_t chunk = 1600;
    std::vector<t::Ev> evs;
    double progress_ms = t::now_ms(); // last accepted push or polled event
    while (pos < a.size()) {
        size_t n = std::min(chunk, a.size() - pos);
        parlance_status st = parlance_session_push_audio(s, a.data() + pos, n);
        if (st == PARLANCE_ERR_OVERRUN) {
            ++overruns;
            // The queue is at its cap: draining it lets the session continue.
            // Check the cap held while we were not polling.
            size_t burst = 0;
            parlance_event *e = nullptr;
            while (parlance_session_poll(s, 0, &e) == PARLANCE_OK && e) {
                evs.push_back(t::take(e));
                ++burst;
            }
            CHECK(burst <= 8);
            if (burst) progress_ms = t::now_ms();
            // Regression: with the input buffer full, an ingest round that
            // resumed blocked frames did not look at the buffer again; with
            // nothing queued and no decode pending the session stopped for
            // good (every push refused, nothing to poll).
            const bool stalled = t::now_ms() - progress_ms > 15000;
            CHECK(!stalled);
            if (stalled) break;
            t::sleep_ms(5);
            continue;
        }
        CHECK_ST(st, PARLANCE_OK);
        pos += n;
        progress_ms = t::now_ms();
    }
    CHECK_EQ(pos, a.size());
    CHECK(overruns > 0);
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    auto rest = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_FINISHED; }, 20000);
    evs.insert(evs.end(), rest.begin(), rest.end());
    int ends = 0, finals = 0;
    for (const auto &e : evs) {
        if (e.kind == PARLANCE_EVENT_SPEECH_END) ++ends;
        if (e.kind == PARLANCE_EVENT_FINAL) ++finals;
        CHECK(e.kind != PARLANCE_EVENT_OVERRUN); // REJECT never drops audio
    }
    CHECK_EQ(ends, 20);
    CHECK_EQ(finals, 20); // no FINAL lost
    CHECK(!evs.empty() && evs.back().kind == PARLANCE_EVENT_FINISHED);
    for (size_t i = 1; i < evs.size(); ++i) CHECK(evs[i].seq > evs[i - 1].seq);
    parlance_session_close(s);
}

void test_flood_drop_oldest() {
    t::Engine eng;
    eng.load("m", "fake:delay=5");
    parlance_session_config c = t::session_config();
    c.max_queued_events = 8;
    c.max_buffered_audio_ms = 1000;
    c.overrun_policy = PARLANCE_OVERRUN_DROP_OLDEST;
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = bursts(20);
    // Push everything without polling: the event queue fills, ingest pauses,
    // the input buffer overflows and the oldest audio is dropped.
    t::push_all(s, a);
    t::sleep_ms(200);
    // The queue is capped.
    std::vector<t::Ev> first;
    parlance_event *e = nullptr;
    while (parlance_session_poll(s, 0, &e) == PARLANCE_OK && e) first.push_back(t::take(e));
    CHECK(first.size() <= 8);
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    auto rest = t::poll_until(s, [](const t::Ev &x) { return x.kind == PARLANCE_EVENT_FINISHED; }, 20000);
    first.insert(first.end(), rest.begin(), rest.end());
    uint32_t dropped = 0;
    int overrun_events = 0, ends = 0, finals = 0;
    for (const auto &x : first) {
        if (x.kind == PARLANCE_EVENT_OVERRUN) {
            ++overrun_events;
            dropped += x.dropped;
        }
        if (x.kind == PARLANCE_EVENT_SPEECH_END) ++ends;
        if (x.kind == PARLANCE_EVENT_FINAL) ++finals;
    }
    CHECK(overrun_events >= 1);
    CHECK(dropped > 0);
    CHECK_EQ(ends, finals); // every endpoint still gets its FINAL
    CHECK(!first.empty() && first.back().kind == PARLANCE_EVENT_FINISHED);
    std::printf("drop_oldest: %d overrun event(s), %u ms dropped, %d utterances kept\n", overrun_events, dropped, finals);
    parlance_level lv;
    lv.struct_size = sizeof(lv);
    parlance_session_get_level(s, &lv);
    CHECK_EQ(lv.audio_ms, uint64_t(a.size() / 16)); // everything was accepted
    parlance_session_close(s);
}

void test_reject_all_or_nothing() {
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session_config c = t::session_config();
    c.max_buffered_audio_ms = 500;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> big = t::tone(0.6);
    CHECK_ST(parlance_session_push_audio(s, big.data(), big.size()), PARLANCE_ERR_OVERRUN);
    CHECK_ST(parlance_session_push_audio(s, big.data(), 8000), PARLANCE_OK);
    parlance_session_close(s);
}

void test_utterance_cap() {
    // max_utterance_ms bounds the decode window, not the utterance: at the
    // cap the window is committed and the utterance continues (one FINAL).
    std::string spec = "fake:delay=5:";
    for (int i = 1; i <= 40; ++i) spec += "w" + std::to_string(i) + " ";
    t::Engine eng;
    eng.load("m", spec.c_str());
    parlance_session_config c = t::session_config();
    c.max_utterance_ms = 2000;
    c.partials = 0;
    c.commit_pause_ms = PARLANCE_COMMIT_OFF;
    parlance_session *s = t::open(eng.e, c);
    const int64_t commits0 = t::counts().commits;
    t::push_all(s, t::tone(7.0));
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    auto evs = t::poll_until(s, [](const t::Ev &x) { return x.kind == PARLANCE_EVENT_FINISHED; }, 20000);
    int finals = 0;
    std::string text;
    for (const auto &x : evs)
        if (x.kind == PARLANCE_EVENT_FINAL) {
            ++finals;
            text = x.text;
        }
    CHECK_EQ(finals, 1);
    CHECK(t::counts().commits - commits0 >= 3); // 7 s through a 2 s window
    // 7 s of audio = words w1..w28 in order, nothing lost or repeated at the cuts.
    std::string expect;
    for (int i = 1; i <= 28; ++i) expect += (i > 1 ? " w" : "w") + std::to_string(i);
    if (text != expect) std::fprintf(stderr, "cap final: %s\n", text.c_str());
    CHECK(text == expect);
    parlance_session_close(s);
}

} // namespace

int main() {
    test_push_never_blocks();
    test_flood_reject();
    test_flood_drop_oldest();
    test_reject_all_or_nothing();
    test_utterance_cap();
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.events, 0);
    CHECK_EQ(c.jobs, 0);
    return t::finish("test_backpressure");
}
