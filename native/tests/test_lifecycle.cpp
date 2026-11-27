// Lifecycle: open/push/finish, reset in every state, cancel, close during a
// decode, engine destroy with live sessions, events outliving the engine.
#include "test_util.h"

namespace {

// 1.5 s tone, 1 s silence, 1.5 s tone, 1 s silence: two utterances.
std::vector<float> two_utterances() {
    std::vector<float> a = t::silence(0.3);
    t::append(a, t::tone(1.5));
    t::append(a, t::silence(1.0));
    t::append(a, t::tone(1.5, 330.0));
    t::append(a, t::silence(1.0));
    return a;
}

bool is_finished(const t::Ev &e) { return e.kind == PARLANCE_EVENT_FINISHED; }

void check_sequence(const std::vector<t::Ev> &evs) {
    for (size_t i = 1; i < evs.size(); ++i) CHECK(evs[i].seq > evs[i - 1].seq);
    for (const auto &e : evs) {
        if (!e.text.empty()) {
            CHECK(e.text.front() != ' ' && e.text.back() != ' ');
        }
    }
}

void test_basic_flow() {
    t::Engine eng;
    eng.load("m", "fake:delay=10");
    parlance_session *s = t::open(eng.e, t::session_config());
    t::push_all(s, two_utterances());
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    CHECK_ST(parlance_session_finish(s), PARLANCE_ERR_INVALID_STATE);
    float x = 0;
    CHECK_ST(parlance_session_push_audio(s, &x, 1), PARLANCE_ERR_INVALID_STATE);
    auto evs = t::poll_until(s, is_finished);
    REQUIRE(!evs.empty());
    CHECK(evs.back().kind == PARLANCE_EVENT_FINISHED);
    check_sequence(evs);
    int starts = 0, ends = 0, finals = 0;
    for (const auto &e : evs) {
        CHECK_EQ(e.gen, 0u);
        if (e.kind == PARLANCE_EVENT_SPEECH_START) {
            ++starts;
            CHECK_EQ(e.utt, uint32_t(starts)); // 1, 2, ...
        }
        if (e.kind == PARLANCE_EVENT_SPEECH_END) {
            ++ends;
            CHECK_EQ(e.utt, uint32_t(ends));
        }
        if (e.kind == PARLANCE_EVENT_FINAL) {
            ++finals;
            CHECK_EQ(e.utt, uint32_t(finals)); // finals arrive in utterance order
            CHECK(!e.text.empty());
            CHECK(e.stable == e.text.size());
            CHECK(e.language == "en");
        }
    }
    CHECK_EQ(starts, 2);
    CHECK_EQ(ends, 2);
    CHECK_EQ(finals, 2);
    parlance_level lv;
    lv.struct_size = sizeof(lv);
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK_EQ(lv.state, PARLANCE_STATE_FINISHED);
    CHECK_EQ(lv.audio_ms, 5300u);
    // Reset after FINISHED makes the session usable again.
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK_EQ(lv.state, PARLANCE_STATE_LISTENING);
    CHECK_EQ(lv.audio_ms, 0u);
    t::push_all(s, two_utterances());
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    evs = t::poll_until(s, is_finished);
    REQUIRE(!evs.empty() && evs.back().kind == PARLANCE_EVENT_FINISHED);
    for (const auto &e : evs) CHECK_EQ(e.gen, 1u);
    CHECK(evs.front().kind == PARLANCE_EVENT_SPEECH_START && evs.front().utt == 1);
    parlance_session_close(s);
}

void test_finish_empty_and_i16() {
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session *s = t::open(eng.e, t::session_config());
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    auto evs = t::poll_until(s, is_finished, 3000);
    REQUIRE(evs.size() == 1);
    CHECK(evs[0].kind == PARLANCE_EVENT_FINISHED);
    parlance_session_close(s);

    // 48 kHz int16 input, VAD off (push-to-talk): one utterance to finish().
    parlance_session_config c = t::session_config();
    c.input_sample_rate = 48000;
    c.vad_mode = PARLANCE_VAD_OFF;
    s = t::open(eng.e, c);
    std::vector<float> f = t::tone(2.0, 300.0, 0.3f, 48000);
    std::vector<int16_t> pcm(f.size());
    for (size_t i = 0; i < f.size(); ++i) pcm[i] = int16_t(f[i] * 32767);
    for (size_t p = 0; p < pcm.size(); p += 4800)
        CHECK_ST(parlance_session_push_audio_i16(s, pcm.data() + p, std::min<size_t>(4800, pcm.size() - p)), PARLANCE_OK);
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    evs = t::poll_until(s, is_finished);
    int finals = 0;
    for (const auto &e : evs)
        if (e.kind == PARLANCE_EVENT_FINAL) {
            ++finals;
            // 2 s / 250 ms per word = 8 words of the default script.
            CHECK(e.text == "the quick brown fox jumps over the lazy");
        }
    CHECK_EQ(finals, 1);
    parlance_session_close(s);
}

parlance_level level(parlance_session *s) {
    parlance_level lv;
    lv.struct_size = sizeof(lv);
    parlance_session_get_level(s, &lv);
    return lv;
}

bool wait_state(parlance_session *s, int state, double ms = 5000) {
    const double end = t::now_ms() + ms;
    while (t::now_ms() < end) {
        if (level(s).state == state) return true;
        t::sleep_ms(2);
    }
    return false;
}

void drain(parlance_session *s) {
    parlance_event *e = nullptr;
    while (parlance_session_poll(s, 0, &e) == PARLANCE_OK && e) parlance_event_free(e);
}

void test_reset_every_state() {
    t::Engine eng;
    eng.load("m", "fake:delay=300");
    parlance_session *s = t::open(eng.e, t::session_config());
    // LISTENING
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    CHECK_EQ(level(s).state, PARLANCE_STATE_LISTENING);
    // SPEECH
    t::push_all(s, t::tone(1.0));
    CHECK(wait_state(s, PARLANCE_STATE_SPEECH));
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    CHECK_EQ(level(s).state, PARLANCE_STATE_LISTENING);
    // FINALIZING (finish with a slow decode in flight)
    t::push_all(s, t::tone(1.0));
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    CHECK_EQ(level(s).state, PARLANCE_STATE_FINALIZING);
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    CHECK_EQ(level(s).state, PARLANCE_STATE_LISTENING);
    // FINISHED
    t::push_all(s, t::tone(0.5));
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    CHECK(wait_state(s, PARLANCE_STATE_FINISHED));
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    // CANCELLED
    t::push_all(s, t::tone(0.5));
    CHECK_ST(parlance_session_cancel(s), PARLANCE_OK);
    CHECK_EQ(level(s).state, PARLANCE_STATE_CANCELLED);
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    CHECK_EQ(level(s).state, PARLANCE_STATE_LISTENING);
    // After all of that: a clean run with the latest generation only.
    drain(s);
    t::push_all(s, two_utterances());
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    auto evs = t::poll_until(s, is_finished, 15000);
    REQUIRE(!evs.empty() && evs.back().kind == PARLANCE_EVENT_FINISHED);
    for (const auto &e : evs) CHECK_EQ(e.gen, 5u);
    check_sequence(evs);
    parlance_session_close(s);
}

void test_cancel_mid_decode() {
    t::Engine eng;
    eng.load("m", "fake:delay=2000");
    parlance_session_config c = t::session_config();
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(1.0);
    t::append(a, t::silence(1.0));
    t::push_all(s, a);
    // Wait until the final decode is in flight (SPEECH_END seen).
    auto evs = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_SPEECH_END; });
    REQUIRE(t::has_kind(evs, PARLANCE_EVENT_SPEECH_END));
    t::sleep_ms(100);
    const double t0 = t::now_ms();
    CHECK_ST(parlance_session_cancel(s), PARLANCE_OK);
    CHECK(t::now_ms() - t0 < 50);
    CHECK_ST(parlance_session_cancel(s), PARLANCE_OK); // idempotent: no second event
    float x = 0;
    CHECK_ST(parlance_session_push_audio(s, &x, 1), PARLANCE_ERR_INVALID_STATE);
    CHECK_ST(parlance_session_finish(s), PARLANCE_ERR_INVALID_STATE);
    // Only CANCELLED arrives; nothing late from the aborted decode.
    std::vector<t::Ev> late;
    const double end = t::now_ms() + 2500;
    while (t::now_ms() < end) {
        parlance_event *e = nullptr;
        if (parlance_session_poll(s, 50, &e) == PARLANCE_OK && e) late.push_back(t::take(e));
    }
    REQUIRE(late.size() == 1);
    CHECK(late[0].kind == PARLANCE_EVENT_CANCELLED);
    // The engine is free again: a reset session decodes normally.
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    t::push_all(s, a);
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    evs = t::poll_until(s, is_finished, 10000);
    CHECK(t::has_kind(evs, PARLANCE_EVENT_FINAL));
    for (const auto &e : evs) CHECK_EQ(e.gen, 1u);
    parlance_session_close(s);
}

void test_close_during_decode() {
    t::Engine eng;
    eng.load("m", "fake:delay=2000");
    parlance_session_config c = t::session_config();
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(1.0);
    t::append(a, t::silence(1.0));
    t::push_all(s, a);
    auto evs = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_SPEECH_END; });
    REQUIRE(t::has_kind(evs, PARLANCE_EVENT_SPEECH_END));
    t::sleep_ms(100);
    const double t0 = t::now_ms();
    parlance_session_close(s);
    const double dt = t::now_ms() - t0;
    if (dt >= 50) std::fprintf(stderr, "close took %.1f ms\n", dt);
    CHECK(dt < 50);
    // The worker notices the abort quickly and the session object goes away.
    const double end = t::now_ms() + 3000;
    while (t::now_ms() < end && t::counts().sessions > 0) t::sleep_ms(5);
    CHECK_EQ(t::counts().sessions, 0);
}

void test_destroy_with_live_sessions() {
    parlance_event *kept = nullptr;
    parlance_session *s1 = nullptr, *s2 = nullptr;
    {
        t::Engine eng;
        eng.load("m", "fake:delay=1000");
        s1 = t::open(eng.e, t::session_config());
        s2 = t::open(eng.e, t::session_config());
        t::push_all(s1, t::tone(1.0));
        std::vector<float> a = t::tone(1.0);
        t::append(a, t::silence(1.0));
        t::push_all(s2, a);
        // Keep an event across the destroy.
        auto evs = t::poll_until(s1, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_SPEECH_START; });
        CHECK(t::has_kind(evs, PARLANCE_EVENT_SPEECH_START));
        t::push_all(s1, t::tone(0.3));
        REQUIRE(parlance_session_poll(s1, 5000, &kept) == PARLANCE_OK);
        // s2: a decode is in flight now (1 s fake delay).
        t::poll_until(s2, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_SPEECH_END; });
        const double t0 = t::now_ms();
        eng.destroy();
        CHECK(t::now_ms() - t0 < 500); // aborts the in-flight decode
    }
    float x = 0;
    CHECK_ST(parlance_session_push_audio(s1, &x, 1), PARLANCE_ERR_SHUTDOWN);
    parlance_event *e = nullptr;
    // Events queued before the destroy are still delivered, then SHUTDOWN,
    // promptly, even with WAIT_FOREVER (R10).
    for (parlance_session *s : {s1, s2}) {
        const double t0 = t::now_ms();
        int drained = 0;
        parlance_status st;
        while ((st = parlance_session_poll(s, PARLANCE_WAIT_FOREVER, &e)) == PARLANCE_OK && e) {
            parlance_event_free(e);
            ++drained;
            REQUIRE(drained < 100);
        }
        CHECK_ST(st, PARLANCE_ERR_SHUTDOWN);
        CHECK(e == nullptr);
        CHECK(t::now_ms() - t0 < 50);
    }
    CHECK_ST(parlance_session_finish(s1), PARLANCE_ERR_SHUTDOWN);
    CHECK_ST(parlance_session_reset(s1), PARLANCE_ERR_SHUTDOWN);
    CHECK_ST(parlance_session_cancel(s1), PARLANCE_ERR_SHUTDOWN);
    parlance_context ctx;
    parlance_context_init(&ctx);
    CHECK_ST(parlance_session_set_context(s1, &ctx), PARLANCE_ERR_SHUTDOWN);
    parlance_level lv;
    lv.struct_size = sizeof(lv);
    CHECK_ST(parlance_session_get_level(s1, &lv), PARLANCE_ERR_SHUTDOWN);
    CHECK_ST(parlance_session_set_notify(s1, nullptr, nullptr), PARLANCE_ERR_SHUTDOWN);
    parlance_session_close(s1);
    parlance_session_close(s2);
    // The event is still readable and freeable.
    REQUIRE(kept != nullptr);
    CHECK(kept->text != nullptr && kept->message != nullptr);
    parlance_event_free(kept);
}

void test_poll_timeout() {
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session *s = t::open(eng.e, t::session_config());
    parlance_event *e = nullptr;
    const double t0 = t::now_ms();
    CHECK_ST(parlance_session_poll(s, 100, &e), PARLANCE_OK);
    const double dt = t::now_ms() - t0;
    CHECK(e == nullptr);
    CHECK(dt >= 90 && dt < 1000);
    // A blocked WAIT_FOREVER poll wakes when an event arrives.
    std::thread pusher([&] {
        t::sleep_ms(100);
        t::push_all(s, t::tone(1.0));
    });
    CHECK_ST(parlance_session_poll(s, PARLANCE_WAIT_FOREVER, &e), PARLANCE_OK);
    REQUIRE(e != nullptr);
    CHECK(e->kind == PARLANCE_EVENT_SPEECH_START);
    parlance_event_free(e);
    pusher.join();
    parlance_session_close(s);
}

} // namespace

int main() {
    test_basic_flow();
    test_finish_empty_and_i16();
    test_reset_every_state();
    test_cancel_mid_decode();
    test_close_during_decode();
    test_destroy_with_live_sessions();
    test_poll_timeout();
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.engines, 0);
    CHECK_EQ(c.events, 0);
    CHECK_EQ(c.jobs, 0);
    CHECK_EQ(c.models, 0);
    CHECK_EQ(c.handles, 0);
    return t::finish("test_lifecycle");
}
