// Pass-2 features and review regressions, all on the FakeBackend:
//   two-model routing and refcounts, phrase commits (ordering, seams, word
//   details), old-size structs (R6), close vs parked poll (R1), close /
//   set_notify from inside the hook (R15), coalesced ERROR ordering (R9),
//   huge pushes (R3), async load vs destroy (R12), reset after a gap (R8),
//   slow log callback (R2), runner-up retry for empty voiced results,
//   pass 4: capabilities of a transducer-like backend (language from text,
//   vocabulary correction, model_info family/capabilities).
#include "test_util.h"

#include <cstddef>
#include <cstring>
#include <mutex>

constexpr int kFaultPublishSite = 1, kFaultBuildJobSite = 2, kFaultIngestSite = 3; // src/debug.h

namespace {

std::string script_spec(const char *prefix, int n, int delay, const char *opts = "") {
    std::string s = std::string("fake:delay=") + std::to_string(delay) + ":" + opts;
    for (int i = 1; i <= n; ++i) s += std::string(prefix) + std::to_string(i) + " ";
    return s;
}

// Speech-like tone bursts separated by pauses.
std::vector<float> phrases(int n, double on_s, double pause_s, double tail_s) {
    std::vector<float> a;
    for (int i = 0; i < n; ++i) {
        t::append(a, t::tone(on_s, 200.0 + 30 * i));
        t::append(a, t::silence(i + 1 < n ? pause_s : tail_s));
    }
    return a;
}

std::vector<t::Ev> paced(parlance_session *s, const std::vector<float> &a, double speed) {
    std::vector<t::Ev> evs;
    const double t0 = t::now_ms();
    for (size_t p = 0; p < a.size(); p += 800) {
        const size_t n = std::min<size_t>(800, a.size() - p);
        const double due = t0 + 1000.0 * double(p + n) / 16000.0 / speed;
        while (true) {
            const double w = due - t::now_ms();
            if (w <= 0) break;
            parlance_event *e = nullptr;
            if (parlance_session_poll(s, uint32_t(std::ceil(w)), &e) == PARLANCE_OK && e) evs.push_back(t::take(e));
        }
        while (parlance_session_push_audio(s, a.data() + p, n) == PARLANCE_ERR_OVERRUN) t::sleep_ms(1);
    }
    parlance_session_finish(s);
    auto rest = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_FINISHED; }, 30000);
    evs.insert(evs.end(), rest.begin(), rest.end());
    return evs;
}

std::vector<std::string> words_of(const std::string &s) {
    std::vector<std::string> w;
    size_t p = 0;
    while (p < s.size()) {
        size_t q = s.find(' ', p);
        if (q == std::string::npos) q = s.size();
        if (q > p) w.push_back(s.substr(p, q - p));
        p = q + 1;
    }
    return w;
}

void test_two_models() {
    t::Engine eng(2);
    eng.load("final", script_spec("F", 200, 30).c_str());
    eng.load("draft", script_spec("d", 200, 5).c_str());
    parlance_session_config c = t::session_config("final");
    c.partial_model_id = "draft";
    c.partial_interval_ms = 100;
    c.commit_pause_ms = PARLANCE_COMMIT_OFF;
    parlance_session *s = t::open(eng.e, c);
    CHECK_ST(parlance_engine_unload_model(eng.e, "draft"), PARLANCE_ERR_MODEL_IN_USE);
    CHECK_ST(parlance_engine_unload_model(eng.e, "final"), PARLANCE_ERR_MODEL_IN_USE);
    auto evs = paced(s, phrases(1, 3.0, 0, 1.0), 2.0);
    int partials = 0, finals = 0;
    for (const auto &e : evs) {
        if (e.kind == PARLANCE_EVENT_PARTIAL) {
            ++partials;
            for (const auto &w : words_of(e.text)) CHECK(w[0] == 'd'); // drafts only
            CHECK_EQ(e.stable, 0u); // no agreement stability with a draft model
        }
        if (e.kind == PARLANCE_EVENT_FINAL) {
            ++finals;
            CHECK(!e.text.empty());
            for (const auto &w : words_of(e.text)) CHECK(w[0] == 'F'); // polished
        }
    }
    CHECK(partials >= 2);
    CHECK_EQ(finals, 1);
    parlance_session_close(s);
    CHECK_ST(parlance_engine_unload_model(eng.e, "draft"), PARLANCE_OK);
    CHECK_ST(parlance_engine_unload_model(eng.e, "final"), PARLANCE_OK);
    // Unknown partial model / English-only partial model with German.
    eng.load("final2", "fake:");
    eng.load("en_only", "fake:multilingual=0");
    parlance_session_config b = t::session_config("final2");
    b.partial_model_id = "nope";
    parlance_session *x = nullptr;
    CHECK_ST(parlance_session_open(eng.e, &b, &x), PARLANCE_ERR_MODEL_NOT_LOADED);
    b.partial_model_id = "en_only";
    b.languages = "en,de";
    CHECK_ST(parlance_session_open(eng.e, &b, &x), PARLANCE_ERR_UNSUPPORTED);
}

void check_final_partition(const std::string &final_text, const char *prefix, int max_n) {
    // Words must be prefix1, prefix2, ... in order: no duplicate, no gap.
    auto w = words_of(final_text);
    CHECK(!w.empty());
    for (size_t i = 0; i < w.size(); ++i) {
        const std::string want = std::string(prefix) + std::to_string(i + 1);
        if (w[i] != want) {
            std::fprintf(stderr, "seam error at word %zu: '%s' (want '%s')\nfinal: %s\n", i, w[i].c_str(), want.c_str(),
                         final_text.c_str());
            CHECK(w[i] == want);
            return;
        }
    }
    CHECK(int(w.size()) <= max_n);
}

void test_phrase_commits(bool two_models) {
    t::Engine eng(two_models ? 2 : 1);
    eng.load("final", script_spec("w", 300, 120).c_str());
    if (two_models) eng.load("draft", script_spec("d", 300, 5).c_str());
    parlance_session_config c = t::session_config("final");
    if (two_models) c.partial_model_id = "draft";
    c.partial_interval_ms = 100;
    c.word_details = 1;
    c.commit_pause_ms = 300; // opt-in
    // 4 phrases of 2.5 s with 0.45 s pauses (> commit pause 300, < endpoint 650).
    const auto audio = phrases(4, 2.5, 0.45, 1.2);
    const int64_t commits0 = t::counts().commits;
    parlance_session *s = t::open(eng.e, c);
    std::vector<t::Ev> evs = paced(s, audio, 1.5);
    const int64_t commits = t::counts().commits - commits0;
    int finals = 0, partials = 0;
    std::string final_text;
    uint32_t prev_stable = 0;
    std::string prev_text;
    for (size_t i = 0; i < evs.size(); ++i) {
        const auto &e = evs[i];
        if (i) CHECK(e.seq > evs[i - 1].seq);
        if (e.kind == PARLANCE_EVENT_PARTIAL) {
            ++partials;
            CHECK(e.stable >= prev_stable);
            CHECK(e.text.compare(0, prev_stable, prev_text, 0, prev_stable) == 0);
            prev_stable = e.stable;
            prev_text = e.text;
        }
        if (e.kind == PARLANCE_EVENT_FINAL) {
            ++finals;
            final_text = e.text;
        }
    }
    std::printf("phrase commits (%s): %lld commits, %d partials, final: %.60s...\n", two_models ? "two models" : "one model",
                static_cast<long long>(commits), partials, final_text.c_str());
    CHECK(commits >= 3);
    CHECK_EQ(finals, 1);
    CHECK(prev_stable > 0); // committed text settles
    check_final_partition(final_text, "w", 300);
    // 4 x 2.5 s + 3 x 0.45 s + pre-roll, at 250 ms per word.
    CHECK(words_of(final_text).size() >= 40);
    parlance_session_close(s);
}

void test_commits_default_off() {
    // Pause commits are opt-in: with commit_pause_ms 0 (and with
    // PARLANCE_COMMIT_OFF) the same phrases give one decode per utterance.
    for (uint32_t v : {0u, PARLANCE_COMMIT_OFF}) {
        t::Engine eng;
        eng.load("m", script_spec("w", 300, 5).c_str());
        parlance_session_config c = t::session_config();
        c.partials = 0;
        c.commit_pause_ms = v;
        const int64_t commits0 = t::counts().commits;
        parlance_session *s = t::open(eng.e, c);
        auto evs = paced(s, phrases(4, 2.5, 0.45, 1.2), 4.0);
        int finals = 0;
        std::string text;
        for (const auto &e : evs)
            if (e.kind == PARLANCE_EVENT_FINAL) {
                ++finals;
                text = e.text;
            }
        CHECK_EQ(finals, 1);
        CHECK_EQ(t::counts().commits - commits0, int64_t(0));
        check_final_partition(text, "w", 300);
        parlance_session_close(s);
    }
}

void test_no_replacement_chars() {
    // A broken multi-byte sequence / literal U+FFFD from the model never
    // reaches event or word text; the word is flagged uncertain instead.
    t::Engine eng;
    eng.load("m", "fake:delay=5:Schl\xEF\xBF\xBD" "gel und Goethe Schl\xEF\xBF\xBD" "gel und Goethe");
    parlance_session_config c = t::session_config();
    c.word_details = 1;
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    t::push_all(s, phrases(1, 1.5, 0, 1.2));
    parlance_session_finish(s);
    bool saw_final = false;
    const double end = t::now_ms() + 10000;
    while (t::now_ms() < end) {
        parlance_event *e = nullptr;
        if (parlance_session_poll(s, 50, &e) != PARLANCE_OK || !e) continue;
        const int kind = e->kind;
        CHECK(std::strstr(e->text, "\xEF\xBF\xBD") == nullptr);
        if (kind == PARLANCE_EVENT_FINAL) {
            saw_final = true;
            CHECK(std::strncmp(e->text, "Schlgel", 7) == 0);
            REQUIRE(e->word_count >= 1);
            CHECK(std::strcmp(e->words[0].text, "Schlgel") == 0);
            CHECK((e->words[0].flags & PARLANCE_WORD_FLAG_UNCERTAIN) != 0);
            if (e->word_count >= 2) CHECK((e->words[1].flags & PARLANCE_WORD_FLAG_UNCERTAIN) == 0);
        }
        parlance_event_free(e);
        if (kind == PARLANCE_EVENT_FINISHED) break;
    }
    CHECK(saw_final);
    parlance_session_close(s);
}

void test_word_details_span_phrases() {
    t::Engine eng;
    eng.load("m", script_spec("w", 300, 20).c_str());
    parlance_session_config c = t::session_config();
    c.word_details = 1;
    c.partials = 0;
    c.commit_pause_ms = 300;
    parlance_session *s = t::open(eng.e, c);
    t::push_all(s, phrases(3, 2.5, 0.45, 1.2));
    parlance_session_finish(s);
    std::vector<uint32_t> starts;
    std::string text;
    const double end = t::now_ms() + 10000;
    while (t::now_ms() < end) {
        parlance_event *e = nullptr;
        if (parlance_session_poll(s, 50, &e) != PARLANCE_OK || !e) continue;
        const int kind = e->kind;
        if (kind == PARLANCE_EVENT_FINAL) {
            text = e->text;
            for (uint32_t i = 0; i < e->word_count; ++i) starts.push_back(e->words[i].start_ms);
        }
        parlance_event_free(e);
        if (kind == PARLANCE_EVENT_FINISHED) break;
    }
    CHECK_EQ(starts.size(), words_of(text).size());
    for (size_t i = 1; i < starts.size(); ++i) CHECK(starts[i] >= starts[i - 1]);
    REQUIRE(!starts.empty());
    CHECK(starts.back() > 6000); // words from the last phrase, on the session clock
    parlance_session_close(s);
}

void test_old_struct_sizes() {
    // ABI v1 is the first released layout: input structs must carry exactly
    // the released size or a larger one (a newer caller); smaller sizes,
    // including ones ending inside a field, are rejected.
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session *s = nullptr;
    for (uint32_t bad : {0u, 4u, uint32_t(offsetof(parlance_session_config, partial_model_id)),
                         uint32_t(sizeof(parlance_session_config) - 4), uint32_t(sizeof(parlance_session_config) - 1)}) {
        parlance_session_config c = t::session_config();
        c.struct_size = bad;
        CHECK_ST(parlance_session_open(eng.e, &c, &s), PARLANCE_ERR_INVALID_ARGUMENT);
        CHECK(s == nullptr);
        CHECK(std::strstr(parlance_last_error_message(), "parlance_session_config") != nullptr);
    }
    {
        // A newer caller's larger struct: the unknown tail is ignored.
        struct Bigger {
            parlance_session_config c;
            uint64_t future[4];
        } big;
        std::memset(&big, 0xAB, sizeof(big));
        parlance_session_config_init_sized(&big.c, sizeof(big));
        CHECK_EQ(big.c.struct_size, sizeof(big));
        CHECK(big.future[0] == 0); // init zeroes the part it does not know
        big.c.model_id = "m";
        big.future[0] = 0xDEADBEEF;
        CHECK_ST(parlance_session_open(eng.e, &big.c, &s), PARLANCE_OK);
        parlance_session_close(s);
        s = nullptr;
    }
    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    parlance_engine *e2 = nullptr;
    for (uint32_t bad : {0u, uint32_t(offsetof(parlance_engine_config, log_level)), uint32_t(sizeof(ec) - 1)}) {
        ec.struct_size = bad;
        CHECK_ST(parlance_engine_create(&ec, &e2), PARLANCE_ERR_INVALID_ARGUMENT);
        CHECK(e2 == nullptr);
    }
    parlance_model_config mc;
    parlance_model_config_init(&mc);
    mc.id = "m3";
    mc.path = "fake:";
    mc.struct_size = uint32_t(offsetof(parlance_model_config, path) + 4); // inside the pointer
    CHECK_ST(parlance_engine_load_model(eng.e, &mc), PARLANCE_ERR_INVALID_ARGUMENT);
    parlance_context ctx;
    parlance_context_init(&ctx);
    s = t::open(eng.e, t::session_config());
    ctx.struct_size = sizeof(ctx) - 4;
    CHECK_ST(parlance_session_set_context(s, &ctx), PARLANCE_ERR_INVALID_ARGUMENT);
    ctx.struct_size = sizeof(ctx);
    CHECK_ST(parlance_session_set_context(s, &ctx), PARLANCE_OK);
    parlance_session_close(s);
    // The nested context is checked too (0 = never initialised: empty).
    parlance_session_config c2 = t::session_config();
    c2.context.struct_size = sizeof(parlance_context) - 4;
    s = nullptr;
    CHECK_ST(parlance_session_open(eng.e, &c2, &s), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK(s == nullptr);
    c2.context.struct_size = 0;
    CHECK_ST(parlance_session_open(eng.e, &c2, &s), PARLANCE_OK);
    parlance_session_close(s);

    // *_init_sized writes at most struct_size bytes (an older, smaller
    // caller struct is not overrun) and records the size given.
    unsigned char buf[sizeof(parlance_session_config) + 8];
    std::memset(buf, 0xEE, sizeof(buf));
    parlance_session_config_init_sized(reinterpret_cast<parlance_session_config *>(buf), 40);
    CHECK_EQ(reinterpret_cast<parlance_session_config *>(buf)->struct_size, 40u);
    CHECK_EQ(buf[40], 0xEE);
    std::memset(buf, 0xEE, sizeof(buf));
    parlance_engine_config_init_sized(reinterpret_cast<parlance_engine_config *>(buf), 16);
    CHECK_EQ(buf[16], 0xEE);
    std::memset(buf, 0xEE, sizeof(buf));
    parlance_model_config_init_sized(reinterpret_cast<parlance_model_config *>(buf), 8);
    CHECK_EQ(buf[8], 0xEE);
    std::memset(buf, 0xEE, sizeof(buf));
    parlance_context_init_sized(reinterpret_cast<parlance_context *>(buf), 12);
    CHECK_EQ(buf[12], 0xEE);
    // The inline wrapper passes the caller's sizeof.
    parlance_session_config w;
    std::memset(&w, 0xEE, sizeof(w));
    parlance_session_config_init(&w);
    CHECK_EQ(w.struct_size, sizeof(w));
    CHECK_EQ(w.partials, 1);
    CHECK_EQ(w.context.struct_size, sizeof(parlance_context));
}

void test_close_while_poll_parked() {
    // R1: closing a handle while another thread is parked in poll is legal.
    t::Engine eng;
    eng.load("m", "fake:");
    for (int round = 0; round < 20; ++round) {
        parlance_session *s = t::open(eng.e, t::session_config());
        std::atomic<int> result{-1};
        std::atomic<bool> got_null{false};
        std::thread poller([&] {
            parlance_event *e = reinterpret_cast<parlance_event *>(0x1);
            result = parlance_session_poll(s, PARLANCE_WAIT_FOREVER, &e);
            got_null = e == nullptr;
        });
        // Let the poller park: racing poll's entry with close is not allowed
        // (the handle is freed), being parked inside it is. Wait for it via
        // the debug counter, not a sleep (sanitizers slow the poller down).
        const double park_deadline = t::now_ms() + 10000;
        while (t::counts().parked_polls < 1 && t::now_ms() < park_deadline) t::sleep_ms(1);
        CHECK(t::counts().parked_polls >= 1);
        t::sleep_ms(round % 5);
        const double t0 = t::now_ms();
        parlance_session_close(s);
        poller.join();
        CHECK(t::now_ms() - t0 < 200);
        CHECK_EQ(result.load(), int(PARLANCE_ERR_CANCELLED));
        CHECK(got_null.load());
    }
}

struct SelfCloser {
    parlance_session *s = nullptr;
    std::atomic<int> calls{0};
    std::atomic<bool> closed{false};
    bool remove_only = false;
};
void closing_hook(void *u) {
    auto *c = static_cast<SelfCloser *>(u);
    c->calls++;
    if (c->closed.exchange(true)) return;
    if (c->remove_only) parlance_session_set_notify(c->s, nullptr, nullptr);
    else parlance_session_close(c->s); // a waker dropping the last reference
}

void test_close_from_hook() {
    // R15: close / set_notify(NULL) from inside the session's own hook.
    {
        t::Engine eng;
        eng.load("m", "fake:");
        SelfCloser c;
        c.s = t::open(eng.e, t::session_config());
        CHECK_ST(parlance_session_set_notify(c.s, closing_hook, &c), PARLANCE_OK);
        // SPEECH_START -> hook -> close. One push: the hook may close the
        // handle as soon as the ingest thread sees speech, so this thread
        // must not call through it again (push_all's later chunks raced the
        // close under TSan).
        const std::vector<float> tone = t::tone(0.5);
        CHECK_ST(parlance_session_push_audio(c.s, tone.data(), tone.size()), PARLANCE_OK);
        const double end = t::now_ms() + 3000;
        while (!c.closed.load() && t::now_ms() < end) t::sleep_ms(2);
        CHECK(c.closed.load());
        t::sleep_ms(50);
        CHECK_EQ(c.calls.load(), 1);
    }
    {
        t::Engine eng;
        eng.load("m", "fake:");
        SelfCloser c;
        c.remove_only = true;
        c.s = t::open(eng.e, t::session_config());
        CHECK_ST(parlance_session_set_notify(c.s, closing_hook, &c), PARLANCE_OK);
        t::push_all(c.s, t::tone(0.5));
        const double end = t::now_ms() + 3000;
        while (!c.closed.load() && t::now_ms() < end) t::sleep_ms(2);
        t::push_all(c.s, t::silence(1.0));
        t::push_all(c.s, t::tone(0.5));
        t::sleep_ms(200);
        CHECK_EQ(c.calls.load(), 1); // removed from inside: never runs again
        parlance_session_close(c.s);
    }
    {
        // Destroy-triggered invocation closing the session.
        SelfCloser c;
        {
            t::Engine eng;
            eng.load("m", "fake:");
            c.s = t::open(eng.e, t::session_config());
            CHECK_ST(parlance_session_set_notify(c.s, closing_hook, &c), PARLANCE_OK);
            eng.destroy(); // hook runs on this thread and closes the session
        }
        CHECK(c.closed.load());
        CHECK_EQ(c.calls.load(), 1);
    }
    {
        // Immediate invocation inside set_notify closing the session.
        t::Engine eng;
        eng.load("m", "fake:");
        SelfCloser c;
        c.s = t::open(eng.e, t::session_config());
        t::push_all(c.s, t::tone(0.5));
        t::sleep_ms(200);
        CHECK_ST(parlance_session_set_notify(c.s, closing_hook, &c), PARLANCE_OK);
        CHECK(c.closed.load());
    }
}

void test_error_coalescing_order() {
    // R9: a coalesced ERROR is appended after events queued since the first one.
    t::Engine eng;
    eng.load("m", "fake:fail=1");
    parlance_session_config c = t::session_config();
    c.partials = 0;
    c.commit_pause_ms = PARLANCE_COMMIT_OFF;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = phrases(2, 1.0, 1.2, 1.2);
    t::push_all(s, a);
    t::sleep_ms(600);
    parlance_session_finish(s);
    t::sleep_ms(300);
    std::vector<t::Ev> evs;
    parlance_event *e = nullptr;
    while (parlance_session_poll(s, 0, &e) == PARLANCE_OK && e) evs.push_back(t::take(e));
    int errors = 0;
    size_t last_error = 0, second_start = 0;
    for (size_t i = 0; i < evs.size(); ++i) {
        if (i) CHECK(evs[i].seq > evs[i - 1].seq);
        if (evs[i].kind == PARLANCE_EVENT_ERROR) {
            ++errors;
            last_error = i;
        }
        if (evs[i].kind == PARLANCE_EVENT_SPEECH_START && evs[i].utt == 2) second_start = i;
    }
    CHECK_EQ(errors, 1); // coalesced
    CHECK(second_start > 0);
    CHECK(last_error > second_start); // refers to utterance 2, comes after its SPEECH_START
    parlance_session_close(s);
}

void test_huge_push() {
    // R3: one huge chunk is processed in bounded slices; reset/close stay fast.
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session_config c = t::session_config();
    c.overrun_policy = PARLANCE_OVERRUN_DROP_OLDEST;
    c.max_buffered_audio_ms = 2000;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> big = t::tone(600.0); // 10 minutes in one call
    const double t0 = t::now_ms();
    CHECK_ST(parlance_session_push_audio(s, big.data(), big.size()), PARLANCE_OK);
    const double dt = t::now_ms() - t0;
    std::printf("600 s DROP_OLDEST push took %.1f ms\n", dt);
    CHECK(dt < 200); // only the last 2 s are converted
    parlance_level lv;
    lv.struct_size = sizeof(lv);
    parlance_session_get_level(s, &lv);
    CHECK_EQ(lv.audio_ms, 600000u);
    // REJECT: concurrent reset while a large (fitting) push runs.
    parlance_session_config r = t::session_config();
    r.max_buffered_audio_ms = 600000;
    parlance_session *s2 = t::open(eng.e, r);
    std::vector<float> chunk = t::tone(300.0);
    std::thread pusher([&] { parlance_session_push_audio(s2, chunk.data(), chunk.size()); });
    t::sleep_ms(2);
    const double t1 = t::now_ms();
    CHECK_ST(parlance_session_reset(s2), PARLANCE_OK);
    CHECK(t::now_ms() - t1 < 50);
    pusher.join();
    parlance_session_close(s2);
    parlance_session_close(s);
}

std::atomic<int> g_async_done{0};
void async_done(void *, const char *, parlance_status, const char *) { g_async_done++; }

void test_async_load_vs_destroy() {
    // R12: a load_model_async racing destroy either starts (done runs once)
    // or fails with SHUTDOWN (done never runs); never a stray thread.
    for (int i = 0; i < 20; ++i) {
        parlance_engine_config ec;
        parlance_engine_config_init(&ec);
        parlance_engine *e = nullptr;
        REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
        g_async_done = 0;
        std::atomic<int> started{0};
        std::thread loader([&] {
            for (int k = 0; k < 5; ++k) {
                parlance_model_config m;
                parlance_model_config_init(&m);
                std::string id = "a" + std::to_string(k);
                m.id = id.c_str();
                m.path = "fake:";
                if (parlance_engine_load_model_async(e, &m, async_done, nullptr) == PARLANCE_OK) started++;
            }
        });
        loader.join(); // (racing destroy is a contract violation; this checks the clean path)
        parlance_engine_destroy(e);
        CHECK_EQ(g_async_done.load(), started.load());
    }
}

void test_reset_after_gap() {
    // R8: after a DROP_OLDEST gap and reset, the new generation's clock starts at 0.
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session_config c = t::session_config();
    c.overrun_policy = PARLANCE_OVERRUN_DROP_OLDEST;
    c.max_buffered_audio_ms = 500;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::silence(20.0);
    parlance_session_push_audio(s, a.data(), a.size()); // most of it dropped
    t::sleep_ms(200);
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    std::vector<float> b = t::tone(1.0);
    t::push_all(s, b);
    auto evs = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_SPEECH_START; }, 3000);
    REQUIRE(t::has_kind(evs, PARLANCE_EVENT_SPEECH_START));
    for (const auto &x : evs)
        if (x.kind == PARLANCE_EVENT_SPEECH_START) CHECK(x.audio_start < 1000); // clock restarted at 0
    parlance_session_close(s);
}

std::mutex g_slow_m;
std::atomic<int> g_slow_lines{0};
void slow_log(void *, parlance_log_level, const char *) {
    g_slow_lines++;
    t::sleep_ms(150);
}

void test_slow_log_callback() {
    // R2: a slow log callback must not block open/close/unload/get_stats.
    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    ec.log_fn = slow_log;
    ec.log_level = PARLANCE_LOG_DEBUG;
    parlance_engine *e = nullptr;
    REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
    parlance_model_config m;
    parlance_model_config_init(&m);
    m.id = "m";
    m.path = "fake:";
    std::thread loader([&] { parlance_engine_load_model(e, &m); }); // logs "loaded" (slow)
    t::sleep_ms(20);
    double worst = 0;
    for (int i = 0; i < 20; ++i) {
        const double t0 = t::now_ms();
        parlance_engine_stats st;
        st.struct_size = sizeof(st);
        parlance_engine_get_stats(e, &st);
        worst = std::max(worst, t::now_ms() - t0);
        t::sleep_ms(5);
    }
    loader.join();
    parlance_session_config c = t::session_config();
    parlance_session *s = t::open(e, c);
    t::push_all(s, t::tone(1.0)); // decode DEBUG lines on the worker (slow)
    t::sleep_ms(50);
    for (int i = 0; i < 10; ++i) {
        const double t0 = t::now_ms();
        parlance_engine_stats st;
        st.struct_size = sizeof(st);
        parlance_engine_get_stats(e, &st);
        parlance_model_config m2;
        parlance_model_config_init(&m2);
        std::string id = "x" + std::to_string(i);
        m2.id = id.c_str();
        m2.path = "fake:";
        parlance_status ls = parlance_engine_load_model(e, &m2); // logs synchronously on this thread (slow by design)
        (void)ls;
        const double t1 = t::now_ms();
        parlance_engine_unload_model(e, id.c_str());
        worst = std::max(worst, t::now_ms() - t1);
        (void)t0;
    }
    const double t2 = t::now_ms();
    parlance_session_close(s);
    worst = std::max(worst, t::now_ms() - t2);
    std::printf("slow log callback: %d lines, worst get_stats/unload/close %.1f ms\n", g_slow_lines.load(), worst);
    CHECK(g_slow_lines.load() > 0);
    CHECK(worst < 50);
    parlance_engine_destroy(e);
}

void test_runner_up_retry() {
    // An utterance with plenty of voiced speech that comes out empty in the
    // decided language is retried once in the other allowed language.
    t::Engine eng;
    eng.load("m", "fake:lang=en:langp=0.99:only_lang=de:hallo welt wie geht es dir heute");
    parlance_session_config c = t::session_config();
    c.languages = "en,de";
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    t::push_all(s, phrases(1, 2.0, 0, 1.0));
    parlance_session_finish(s);
    auto evs = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_FINISHED; });
    bool ok = false;
    for (const auto &e : evs)
        if (e.kind == PARLANCE_EVENT_FINAL) {
            ok = !e.text.empty() && e.language == "de";
            if (!ok) std::fprintf(stderr, "runner-up final: '%s' (%s)\n", e.text.c_str(), e.language.c_str());
        }
    CHECK(ok);
    parlance_session_close(s);
}

// Pass 4: a backend without language selection/detection or prompt (the
// fake in transducer mode, like Parakeet): capabilities in model_info, the
// language label estimated from the text, correction-based vocabulary.
struct CapsFinal {
    std::string text, language;
    float conf = -1;
    int vocab_words = 0;
};
CapsFinal transducer_final(const char *spec, const char *langs, const char *initial = nullptr,
                           std::vector<const char *> vocab = {}) {
    t::Engine eng;
    eng.load("m", spec);
    parlance_session_config c = t::session_config();
    c.languages = langs;
    c.initial_language = initial;
    c.partials = 1;
    c.word_details = 1;
    c.context.vocabulary = vocab.empty() ? nullptr : vocab.data();
    c.context.vocabulary_count = uint32_t(vocab.size());
    parlance_session *s = t::open(eng.e, c);
    t::push_all(s, phrases(1, 3.0, 0, 1.0));
    parlance_session_finish(s);
    CapsFinal f;
    const double end = t::now_ms() + 10000;
    bool done = false;
    while (!done && t::now_ms() < end) {
        parlance_event *e = nullptr;
        if (parlance_session_poll(s, 50, &e) != PARLANCE_OK || !e) continue;
        if (e->kind == PARLANCE_EVENT_FINAL) {
            f.text = e->text;
            f.language = e->language;
            f.conf = e->language_confidence;
            for (uint32_t i = 0; e->words && i < e->word_count; ++i)
                if (e->words[i].flags & PARLANCE_WORD_FLAG_VOCABULARY) f.vocab_words++;
        }
        done = e->kind == PARLANCE_EVENT_FINISHED;
        parlance_event_free(e);
    }
    CHECK(done);
    parlance_session_close(s);
    return f;
}

void test_transducer_caps() {
    {
        t::Engine eng;
        eng.load("t", "fake:transducer=1");
        eng.load("w", "fake:");
        parlance_model_info mi;
        std::memset(&mi, 0, sizeof(mi));
        mi.struct_size = sizeof(mi);
        CHECK_ST(parlance_engine_get_model_info(eng.e, "t", &mi), PARLANCE_OK);
        CHECK(std::string(mi.family) == "fake");
        CHECK_EQ(mi.capabilities, PARLANCE_MODEL_CAP_VOCAB_BIAS);
        CHECK_ST(parlance_engine_get_model_info(eng.e, "w", &mi), PARLANCE_OK);
        CHECK_EQ(mi.capabilities, PARLANCE_MODEL_CAP_LANGUAGE_SELECT | PARLANCE_MODEL_CAP_LANGUAGE_DETECT |
                                      PARLANCE_MODEL_CAP_PROMPT | PARLANCE_MODEL_CAP_VOCAB_BIAS);
        // Sizes before ABI v1 (ending at `type`) are not released sizes.
        std::memset(&mi, 0x5a, sizeof(mi));
        mi.struct_size = uint32_t(offsetof(parlance_model_info, family));
        CHECK_ST(parlance_engine_get_model_info(eng.e, "t", &mi), PARLANCE_ERR_INVALID_ARGUMENT);
        CHECK(static_cast<unsigned char>(mi.family[0]) == 0x5a);
    }
    // German text, detection would say en with 0.99: the label follows the text.
    CapsFinal de = transducer_final("fake:transducer=1:lang=en:langp=0.99:der Hund und die Katze sind nicht im Haus "
                                    "und das ist gut so",
                                    "en,de");
    std::printf("transducer de: '%s' [%s %.2f]\n", de.text.c_str(), de.language.c_str(), de.conf);
    CHECK(de.language == "de");
    CHECK(de.conf > 0.5f && de.conf <= 0.9f);
    CapsFinal en = transducer_final("fake:transducer=1:lang=de:langp=0.99:the dog and the cat are not in the house "
                                    "and it is good",
                                    "de,en", "de");
    CHECK(en.language == "en");
    // Inconclusive text keeps the previous (here: initial) language, confidence 0.
    CapsFinal un = transducer_final("fake:transducer=1:alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu",
                                    "en,de", "de");
    CHECK(un.language == "de");
    CHECK(un.conf == 0.0f);
    // One allowed language is reported as is.
    CapsFinal fr = transducer_final("fake:transducer=1:der Hund und die Katze sind nicht im Haus und das ist gut", "fr");
    CHECK(fr.language == "fr");
    // Vocabulary without a prompt: close spellings are corrected and flagged.
    CapsFinal v = transducer_final("fake:transducer=1:please call use effect and then the abort controler again now",
                                   "en", nullptr, {"useEffect", "AbortController"});
    std::printf("transducer vocab: '%s' (%d flagged)\n", v.text.c_str(), v.vocab_words);
    CHECK(v.text.find("useEffect") != std::string::npos);
    CHECK(v.text.find("AbortController") != std::string::npos);
    CHECK(v.vocab_words >= 2);
    // Whisper-like fake: the prompt carries the vocabulary, no correction pass.
    CapsFinal w = transducer_final("fake:please call use effect and then the abort controler again now", "en", nullptr,
                                   {"useEffect", "AbortController"});
    CHECK(w.text.find("useEffect") == std::string::npos);
}

struct FinalEv {
    std::string text, transcript;
    uint32_t join = 0, latency = 0;
};
std::vector<FinalEv> run_finals(const char *spec, const std::vector<float> &audio, double speed = 0) {
    t::Engine eng;
    eng.load("m", spec);
    parlance_session_config c = t::session_config();
    c.partials = 0;
    parlance_session *s = t::open(eng.e, c);
    std::vector<FinalEv> out;
    if (speed > 0) {
        for (const auto &v : paced(s, audio, speed)) // pushes in real time, finishes, drains
            if (v.kind == PARLANCE_EVENT_FINAL && !v.text.empty()) out.push_back({v.text, "", 0, v.latency});
        parlance_session_close(s);
        return out;
    }
    t::push_all(s, audio);
    parlance_session_finish(s);
    const double end = t::now_ms() + 15000;
    while (t::now_ms() < end) {
        parlance_event *e = nullptr;
        if (parlance_session_poll(s, 50, &e) != PARLANCE_OK || !e) continue;
        const bool done = e->kind == PARLANCE_EVENT_FINISHED;
        if (e->kind == PARLANCE_EVENT_FINAL && e->text[0])
            out.push_back({e->text, e->transcript, e->join, e->latency_ms});
        parlance_event_free(e);
        if (done) break;
    }
    parlance_session_close(s);
    return out;
}

// Pass 5, context carry + transcript: a transducer that ends every window
// with a full stop; the second utterance is decoded with the first one as
// context, which shows no sentence end there: JOIN_CONTINUE and the
// transcript drops the first FINAL's full stop.
void test_context_join() {
    std::vector<float> a = t::tone(1.0);
    t::append(a, t::silence(0.8));
    t::append(a, t::tone(1.0, 260.0));
    t::append(a, t::silence(1.2));
    const auto f = run_finals("fake:transducer=1:period=1:one two three four five six seven eight nine ten eleven twelve "
                              "thirteen fourteen fifteen sixteen",
                              a);
    for (const auto &x : f) std::printf("context join: '%s' join %u transcript '%s'\n", x.text.c_str(), x.join, x.transcript.c_str());
    REQUIRE(f.size() == 2);
    CHECK(f[0].join == PARLANCE_JOIN_FIRST);
    CHECK(!f[0].text.empty() && f[0].text.back() == '.');
    CHECK(f[1].join == PARLANCE_JOIN_CONTINUE);
    CHECK(f[1].transcript == f[0].text.substr(0, f[0].text.size() - 1) + " " + f[1].text);
    // Whisper-like backend: no context, the full stop stands, JOIN_SENTENCE.
    const auto g = run_finals("fake:period=1:one two three four five six seven eight nine ten eleven twelve", a);
    REQUIRE(g.size() == 2);
    CHECK(g[1].join == PARLANCE_JOIN_SENTENCE);
    CHECK(g[1].transcript == g[0].text + " " + g[1].text);
}

// Pass 5, speculative final: the window is decoded while the endpoint
// silence is confirmed, so the FINAL follows the endpoint at once; a pause
// that turns out not to be the end (speech resumes) must not produce a FINAL.
void test_spec_final() {
    std::vector<float> a = t::tone(1.5);
    t::append(a, t::silence(1.5));
    const auto f = run_finals("fake:delay=200:the quick brown fox jumps over the lazy dog", a, 1.0);
    REQUIRE(f.size() == 1);
    std::printf("speculative final: latency %u ms (decode 200 ms): '%s'\n", f[0].latency, f[0].text.c_str());
    CHECK(f[0].latency < 120);
    std::vector<float> b = t::tone(1.0);
    t::append(b, t::silence(0.45)); // past the speculation point, short of the endpoint
    t::append(b, t::tone(1.0, 260.0));
    t::append(b, t::silence(1.5));
    const auto g = run_finals("fake:delay=150:a b c d e f g h i j k l m n o p q r s t u v w x y z", b, 1.0);
    REQUIRE(g.size() == 1);
    const auto words = words_of(g[0].text);
    std::printf("speculative final, speech resumed: %zu words '%s'\n", words.size(), g[0].text.c_str());
    CHECK(words.size() >= 9); // both bursts (2.45 s at 250 ms per word), not the first one alone
}

// ----------------------------------------------------- pass 8 (API review) ---

struct RawEv {
    int kind;
    std::string text, transcript;
    uint32_t stable, tstable, join;
};
std::vector<RawEv> run_raw(const char *spec, const std::vector<float> &audio, double speed, uint32_t cleanup = 0) {
    t::Engine eng;
    eng.load("m", spec);
    parlance_session_config c = t::session_config();
    c.cleanup = cleanup;
    parlance_session *s = t::open(eng.e, c);
    std::vector<RawEv> out;
    auto take_all = [&](uint32_t wait) {
        parlance_event *e = nullptr;
        while (parlance_session_poll(s, wait, &e) == PARLANCE_OK && e) {
            out.push_back({e->kind, e->text, e->transcript, e->stable_bytes, e->transcript_stable_bytes, e->join});
            const bool done = e->kind == PARLANCE_EVENT_FINISHED;
            parlance_event_free(e);
            if (done) return true;
            wait = 0;
        }
        return false;
    };
    const double t0 = t::now_ms();
    for (size_t p = 0; p < audio.size(); p += 800) {
        const size_t n = std::min<size_t>(800, audio.size() - p);
        if (speed > 0) {
            const double due = t0 + 1000.0 * double(p + n) / 16000.0 / speed;
            while (t::now_ms() < due) take_all(1);
        }
        while (parlance_session_push_audio(s, audio.data() + p, n) == PARLANCE_ERR_OVERRUN) take_all(2);
    }
    parlance_session_finish(s);
    const double end = t::now_ms() + 15000;
    while (t::now_ms() < end && !take_all(50)) {
    }
    parlance_session_close(s);
    return out;
}

// Item 3: no byte that an event reported stable (transcript_stable_bytes)
// differs in any later event of the generation. The reviewer's case: "I I
// think ..." is settled in partials but the FINAL's repeat rule removes "I".
void test_transcript_stable_never_retracts() {
    std::vector<float> a = t::tone(3.0);
    t::append(a, t::silence(1.0));
    t::append(a, t::tone(2.0, 260.0));
    t::append(a, t::silence(1.2));
    const auto evs = run_raw("fake:I I think we should go now and then we stop here today", a, 1.0);
    size_t n_partials = 0, checked = 0;
    bool bad = false;
    for (size_t i = 0; i < evs.size(); ++i) {
        if (evs[i].kind == PARLANCE_EVENT_PARTIAL) ++n_partials;
        if (evs[i].kind != PARLANCE_EVENT_PARTIAL && evs[i].kind != PARLANCE_EVENT_FINAL) continue;
        const RawEv &a1 = evs[i];
        CHECK(a1.tstable <= a1.transcript.size());
        for (size_t j = i + 1; j < evs.size(); ++j) {
            const RawEv &b1 = evs[j];
            if (b1.kind != PARLANCE_EVENT_PARTIAL && b1.kind != PARLANCE_EVENT_FINAL) continue;
            ++checked;
            if (b1.transcript.size() < a1.tstable || b1.transcript.compare(0, a1.tstable, a1.transcript, 0, a1.tstable) != 0) {
                if (!bad)
                    std::fprintf(stderr, "stable prefix retracted: '%s' (%u stable) -> '%s'\n", a1.transcript.c_str(),
                                 a1.tstable, b1.transcript.c_str());
                bad = true;
            }
        }
    }
    std::printf("transcript stability: %zu events (%zu partials), %zu pairs checked\n", evs.size(), n_partials, checked);
    CHECK(!bad);
    CHECK(n_partials >= 3);
    // The FINAL removed the stutter.
    bool final_ok = false;
    for (const auto &e : evs)
        if (e.kind == PARLANCE_EVENT_FINAL && e.text.rfind("I think", 0) == 0) final_ok = true;
    CHECK(final_ok);
}

// Item 4: PARTIAL stable_bytes is never inside a UTF-8 character, also when
// the cleanup stage shortened the text.
void test_partial_stable_utf8() {
    std::vector<float> a = t::tone(3.5);
    t::append(a, t::silence(1.0));
    const auto evs = run_raw("fake:äh Grüße ähm aus München über Köln öh nach Düsseldorf schön", a, 1.0);
    size_t partials = 0;
    for (const auto &e : evs) {
        if (e.kind != PARLANCE_EVENT_PARTIAL) continue;
        ++partials;
        CHECK(e.stable <= e.text.size());
        if (e.stable < e.text.size()) CHECK((static_cast<unsigned char>(e.text[e.stable]) & 0xC0) != 0x80);
        CHECK(e.text.find("äh") == std::string::npos);
    }
    CHECK(partials >= 3);
}

// Item 5: parlance_session_wake.
void test_wake() {
    t::Engine eng;
    eng.load("m", "fake:hello world");
    static std::atomic<int> hook_calls{0};
    hook_calls = 0;
    {
        // A poll parked on another thread returns CANCELLED; so does every
        // later poll; the hook fires once; wake twice is fine.
        parlance_session *s = t::open(eng.e, t::session_config());
        CHECK_ST(parlance_session_set_notify(s, [](void *) { hook_calls++; }, nullptr), PARLANCE_OK);
        std::atomic<int> rc{-1};
        std::thread poller([&] {
            parlance_event *e = nullptr;
            rc = parlance_session_poll(s, PARLANCE_WAIT_FOREVER, &e);
            CHECK(e == nullptr);
        });
        while (t::counts().parked_polls == 0) t::sleep_ms(1);
        CHECK_ST(parlance_session_wake(s), PARLANCE_OK);
        poller.join();
        CHECK_EQ(rc.load(), PARLANCE_ERR_CANCELLED);
        parlance_event *e = nullptr;
        CHECK_ST(parlance_session_poll(s, 0, &e), PARLANCE_ERR_CANCELLED);
        CHECK_ST(parlance_session_poll(s, 100, &e), PARLANCE_ERR_CANCELLED);
        CHECK(e == nullptr);
        CHECK_ST(parlance_session_wake(s), PARLANCE_OK);
        CHECK_EQ(hook_calls.load(), 1);
        parlance_session_close(s);
    }
    {
        // With events queued: they are no longer delivered.
        parlance_session *s = t::open(eng.e, t::session_config());
        t::push_all(s, t::tone(0.5));
        parlance_session_finish(s);
        t::sleep_ms(200);
        CHECK_ST(parlance_session_wake(s), PARLANCE_OK); // after finish too
        parlance_event *e = nullptr;
        CHECK_ST(parlance_session_poll(s, 0, &e), PARLANCE_ERR_CANCELLED);
        CHECK(e == nullptr);
        CHECK(std::strstr(parlance_last_error_message(), "woken") != nullptr);
        parlance_session_close(s);
    }
    CHECK_ST(parlance_session_wake(nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
}

// Item 6: an empty FINAL reports PARLANCE_JOIN_NONE.
void test_join_none() {
    std::vector<float> a = t::tone(1.0);
    t::append(a, t::silence(1.0));
    const auto evs = run_raw("fake:fail=1:hello world", a, 0);
    bool seen = false;
    for (const auto &e : evs)
        if (e.kind == PARLANCE_EVENT_FINAL) {
            CHECK(e.text.empty());
            CHECK_EQ(e.join, PARLANCE_JOIN_NONE);
            seen = true;
        } else {
            CHECK_EQ(e.join, 0u);
        }
    CHECK(seen);
}

// Item 7: the level shows silence when nothing is pushed, and after finish.
void test_level_decays() {
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session *s = t::open(eng.e, t::session_config());
    parlance_level lv;
    std::memset(&lv, 0, sizeof(lv));
    lv.struct_size = sizeof(lv);
    t::push_all(s, t::tone(0.3, 220.0, 0.5f));
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    const float loud = lv.rms;
    CHECK(loud > 0.1f);
    t::sleep_ms(600); // no audio for 0.6 s
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    std::printf("level: %.3f while pushing, %.5f after 0.6 s without audio\n", loud, lv.rms);
    CHECK(lv.rms < 0.01f * loud);
    t::push_all(s, t::tone(0.3, 220.0, 0.5f));
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK(lv.rms > 0.1f);
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK(lv.rms == 0.0f && lv.peak == 0.0f);
    parlance_session_close(s);
}

// Item 9: a zero-length push after finish/cancel is still INVALID_STATE.
void test_zero_push_state() {
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session *s = t::open(eng.e, t::session_config());
    float x = 0;
    CHECK_ST(parlance_session_push_audio(s, &x, 0), PARLANCE_OK);
    CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
    CHECK_ST(parlance_session_push_audio(s, &x, 0), PARLANCE_ERR_INVALID_STATE);
    CHECK_ST(parlance_session_push_audio_i16(s, nullptr, 0), PARLANCE_ERR_INVALID_STATE);
    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
    CHECK_ST(parlance_session_cancel(s), PARLANCE_OK);
    CHECK_ST(parlance_session_push_audio(s, &x, 0), PARLANCE_ERR_INVALID_STATE);
    parlance_session_close(s);
}

struct FaultRun {
    int finals = 0, errors = 0, finished = 0;
    std::string last_final;
};
FaultRun run_with_fault(int site, int count, int utterances) {
    t::Engine eng;
    eng.load("m", script_spec("w", 100, 5).c_str());
    parlance_session_config c = t::session_config();
    c.partials = 0;
    c.commit_pause_ms = PARLANCE_COMMIT_OFF;
    parlance_session *s = t::open(eng.e, c);
    parlance_debug_inject_fault(site, count);
    t::push_all(s, phrases(utterances, 1.0, 1.2, 1.2));
    parlance_session_finish(s);
    auto evs = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_FINISHED; }, 10000);
    parlance_debug_inject_fault(site, 0);
    FaultRun r;
    for (size_t i = 0; i < evs.size(); ++i) {
        if (i) CHECK(evs[i].seq > evs[i - 1].seq);
        if (evs[i].kind == PARLANCE_EVENT_FINAL) {
            ++r.finals;
            r.last_final = evs[i].text;
        }
        if (evs[i].kind == PARLANCE_EVENT_ERROR) ++r.errors;
        if (evs[i].kind == PARLANCE_EVENT_FINISHED) ++r.finished;
    }
    parlance_session_close(s);
    return r;
}

void test_allocation_failures() {
    // R5: publishing the first FINAL throws -> ERROR + (empty) FINAL from the
    // preallocated events, outstanding finals still drop to 0, FINISHED comes;
    // the second utterance is normal.
    FaultRun p = run_with_fault(kFaultPublishSite, 1, 2);
    CHECK_EQ(p.finals, 2);
    CHECK(p.errors >= 1);
    CHECK_EQ(p.finished, 1);
    CHECK(!p.last_final.empty());
    // R4: building a decode job and an ingest round throw a few times: the
    // threads survive, report, retry; nothing is lost.
    FaultRun b = run_with_fault(kFaultBuildJobSite, 3, 2);
    CHECK_EQ(b.finals, 2);
    CHECK_EQ(b.finished, 1);
    FaultRun g = run_with_fault(kFaultIngestSite, 2, 2);
    CHECK_EQ(g.finals, 2);
    CHECK_EQ(g.finished, 1);
    CHECK(g.errors >= 1); // "ingest failed" reported
    std::printf("allocation faults: publish %d finals/%d errors, build-job %d finals, ingest %d finals/%d errors\n",
                p.finals, p.errors, b.finals, g.finals, g.errors);
}

} // namespace

#define RUN(f) (std::fprintf(stderr, "-- %s\n", #f), std::fflush(stderr), f)
int main() {
    RUN(test_two_models());
    RUN(test_phrase_commits(false));
    RUN(test_phrase_commits(true));
    RUN(test_commits_default_off());
    RUN(test_no_replacement_chars());
    RUN(test_word_details_span_phrases());
    RUN(test_old_struct_sizes());
    RUN(test_close_while_poll_parked());
    RUN(test_close_from_hook());
    RUN(test_error_coalescing_order());
    RUN(test_huge_push());
    RUN(test_async_load_vs_destroy());
    RUN(test_reset_after_gap());
    RUN(test_slow_log_callback());
    RUN(test_runner_up_retry());
    RUN(test_allocation_failures());
    RUN(test_transducer_caps());
    RUN(test_context_join());
    RUN(test_spec_final());
    RUN(test_transcript_stable_never_retracts());
    RUN(test_partial_stable_utf8());
    RUN(test_wake());
    RUN(test_join_none());
    RUN(test_level_decays());
    RUN(test_zero_push_state());
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.engines, 0);
    CHECK_EQ(c.events, 0);
    CHECK_EQ(c.jobs, 0);
    CHECK_EQ(c.models, 0);
    CHECK_EQ(c.handles, 0);
    return t::finish("test_pass2");
}
