// API contract: argument validation, struct_size handling, init defaults,
// status/error strings, model registry rules.
#include "test_util.h"

#include <atomic>
#include <mutex>

namespace {

void test_strings() {
    for (int s : {0, 1, 2, 3, 4, 10, 11, 12, 13, 14, 20, 21, 22, 23, 30, 31, 40, 41, 999}) {
        const char *str = parlance_status_string(static_cast<parlance_status>(s));
        CHECK(str != nullptr && str[0] != '\0');
    }
    CHECK(std::strcmp(parlance_status_string(PARLANCE_OK), "ok") == 0);
    CHECK(parlance_abi_version() == PARLANCE_ABI_VERSION);
    CHECK(parlance_version_string()[0] != '\0');
    CHECK(std::strstr(parlance_build_info(), "parlance") != nullptr);
    CHECK(parlance_last_error_message() != nullptr);
}

void test_init_defaults() {
    parlance_engine_config ec;
    std::memset(&ec, 0xAB, sizeof(ec));
    parlance_engine_config_init(&ec);
    CHECK_EQ(ec.struct_size, sizeof(ec));
    CHECK_EQ(ec.gpu, PARLANCE_GPU_AUTO);
    CHECK_EQ(ec.log_level, PARLANCE_LOG_WARN);
    CHECK_EQ(ec.num_threads, 0u);
    CHECK(ec.vad_model_path == nullptr && ec.log_fn == nullptr);

    parlance_session_config sc;
    std::memset(&sc, 0xAB, sizeof(sc));
    parlance_session_config_init(&sc);
    CHECK_EQ(sc.struct_size, sizeof(sc));
    CHECK_EQ(sc.partials, 1);
    CHECK_EQ(sc.quality, PARLANCE_QUALITY_BALANCED);
    CHECK_EQ(sc.suppress_hallucinations, 1);
    CHECK_EQ(sc.vad_mode, PARLANCE_VAD_AUTO);
    CHECK_EQ(sc.overrun_policy, PARLANCE_OVERRUN_REJECT);
    CHECK_EQ(sc.context.struct_size, sizeof(parlance_context));
    CHECK(sc.model_id == nullptr && sc.languages == nullptr && sc.context.vocabulary == nullptr);

    parlance_model_config mc;
    parlance_model_config_init(&mc);
    CHECK_EQ(mc.struct_size, sizeof(mc));
    CHECK(mc.id == nullptr && mc.path == nullptr && mc.flags == 0);

    // NULL is tolerated.
    parlance_engine_config_init(nullptr);
    parlance_session_config_init(nullptr);
    parlance_model_config_init(nullptr);
    parlance_context_init(nullptr);
}

void test_engine_create_validation() {
    parlance_engine *e = reinterpret_cast<parlance_engine *>(0x1);
    parlance_engine_config c;
    parlance_engine_config_init(&c);
    CHECK_ST(parlance_engine_create(&c, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_engine_create(nullptr, &e), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK(e == nullptr);
    CHECK(parlance_last_error_message()[0] != '\0');

    auto bad = [&](void (*mut)(parlance_engine_config &), parlance_status want) {
        parlance_engine_config x;
        parlance_engine_config_init(&x);
        mut(x);
        parlance_engine *eng = nullptr;
        CHECK_ST(parlance_engine_create(&x, &eng), want);
        CHECK(eng == nullptr);
    };
    bad([](parlance_engine_config &x) { x.struct_size = 8; }, PARLANCE_ERR_INVALID_ARGUMENT);
    bad([](parlance_engine_config &x) { x.num_threads = 65; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_engine_config &x) { x.max_parallel_decodes = 9; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_engine_config &x) { x.gpu = 7; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_engine_config &x) { x.gpu_device = -1; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_engine_config &x) { x.log_level = 9; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_engine_config &x) { x.vad_model_path = "definitely/missing/vad.bin"; }, PARLANCE_ERR_MODEL_NOT_FOUND);

    // A larger struct_size (newer header) is accepted.
    struct Bigger {
        parlance_engine_config c;
        char extra[32];
    } big;
    std::memset(&big, 0, sizeof(big));
    parlance_engine_config_init(&big.c);
    big.c.struct_size = sizeof(big);
    parlance_engine *eng = nullptr;
    CHECK_ST(parlance_engine_create(&big.c, &eng), PARLANCE_OK);
    parlance_engine_destroy(eng);
    parlance_engine_destroy(nullptr);
}

std::mutex g_log_m;
int g_log_lines = 0;
void count_log(void *, parlance_log_level, const char *msg) {
    std::lock_guard<std::mutex> lk(g_log_m);
    CHECK(msg != nullptr);
    ++g_log_lines;
}

void test_logging() {
    parlance_engine_config c;
    parlance_engine_config_init(&c);
    c.log_fn = count_log;
    c.log_level = PARLANCE_LOG_INFO;
    parlance_engine *e = nullptr;
    CHECK_ST(parlance_engine_create(&c, &e), PARLANCE_OK);
    parlance_engine_destroy(e);
    std::lock_guard<std::mutex> lk(g_log_m);
    CHECK(g_log_lines > 0); // "engine started" at INFO
}

void test_models() {
    t::Engine eng;
    parlance_model_config m;
    parlance_model_config_init(&m);
    CHECK_ST(parlance_engine_load_model(nullptr, &m), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_engine_load_model(eng.e, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    m.id = nullptr;
    m.path = "fake:";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_INVALID_ARGUMENT);
    m.id = "";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_INVALID_ARGUMENT);
    std::string long_id(64, 'x');
    m.id = long_id.c_str();
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_INVALID_ARGUMENT);
    m.id = "\xff\xfe";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_INVALID_ARGUMENT);
    m.id = "a";
    m.path = nullptr;
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_INVALID_ARGUMENT);
    m.path = "definitely/missing/model.bin";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_MODEL_NOT_FOUND);
    m.path = "fake:bogus=1:words";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_MODEL_INVALID);
    m.path = "fake:delay=abc";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_MODEL_INVALID);
    m.flags = 0x80;
    m.path = "fake:";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_INVALID_CONFIG);
    m.flags = 0;
    // A file that is not a ggml model.
    {
        const char *p = "test_api_not_a_model.bin";
        std::FILE *f = std::fopen(p, "wb");
        REQUIRE(f);
        std::fputs("this is not a model", f);
        std::fclose(f);
        m.path = p;
#if 1
        parlance_status st = parlance_engine_load_model(eng.e, &m);
        CHECK(st == PARLANCE_ERR_MODEL_INVALID || st == PARLANCE_ERR_UNSUPPORTED);
#endif
        std::remove(p);
    }
    m.path = "fake:the quick brown fox";
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_OK);
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_ERR_MODEL_EXISTS);

    parlance_model_info info;
    std::memset(&info, 0, sizeof(info));
    info.struct_size = sizeof(info);
    CHECK_ST(parlance_engine_get_model_info(eng.e, "nope", &info), PARLANCE_ERR_MODEL_NOT_LOADED);
    CHECK(std::strstr(parlance_last_error_message(), "nope") != nullptr);
    CHECK_ST(parlance_engine_get_model_info(eng.e, "a", &info), PARLANCE_OK);
    CHECK_EQ(info.struct_size, sizeof(info));
    CHECK(std::strcmp(info.id, "a") == 0);
    CHECK(std::strcmp(info.type, "fake") == 0);
    CHECK_EQ(info.multilingual, 1);
    // Only released sizes (ABI v1: exactly sizeof) or larger are accepted;
    // 0 and smaller sizes are rejected and nothing is written.
    unsigned char buf[sizeof(parlance_model_info) + 16];
    for (uint32_t bad : {0u, 4u, 8u, uint32_t(sizeof(parlance_model_info) - 4)}) {
        std::memset(buf, 0xEE, sizeof(buf));
        parlance_model_info *small = reinterpret_cast<parlance_model_info *>(buf);
        small->struct_size = bad;
        CHECK_ST(parlance_engine_get_model_info(eng.e, "a", small), PARLANCE_ERR_INVALID_ARGUMENT);
        CHECK_EQ(buf[sizeof(uint32_t)], 0xEE);
    }
    // A newer caller (larger struct): our size is written and reported.
    std::memset(buf, 0xEE, sizeof(buf));
    parlance_model_info *big = reinterpret_cast<parlance_model_info *>(buf);
    big->struct_size = sizeof(buf);
    CHECK_ST(parlance_engine_get_model_info(eng.e, "a", big), PARLANCE_OK);
    CHECK_EQ(big->struct_size, sizeof(parlance_model_info));
    CHECK_EQ(buf[sizeof(parlance_model_info)], 0xEE);

    CHECK_ST(parlance_engine_unload_model(eng.e, "nope"), PARLANCE_ERR_MODEL_NOT_LOADED);
    CHECK_ST(parlance_engine_unload_model(eng.e, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);

    // In use while a session references it.
    parlance_session_config sc = t::session_config("a");
    parlance_session *s = t::open(eng.e, sc);
    CHECK_ST(parlance_engine_unload_model(eng.e, "a"), PARLANCE_ERR_MODEL_IN_USE);
    parlance_session_close(s);
    CHECK_ST(parlance_engine_unload_model(eng.e, "a"), PARLANCE_OK);
    CHECK_ST(parlance_engine_get_model_info(eng.e, "a", &info), PARLANCE_ERR_MODEL_NOT_LOADED);
    // The id can be reused.
    CHECK_ST(parlance_engine_load_model(eng.e, &m), PARLANCE_OK);
}

struct AsyncResult {
    std::atomic<int> calls{0};
    std::atomic<int> status{-1};
};
void on_loaded(void *user, const char *id, parlance_status st, const char *msg) {
    auto *r = static_cast<AsyncResult *>(user);
    CHECK(id && msg);
    r->status = st;
    r->calls++;
}

void test_async_load() {
    t::Engine eng;
    parlance_model_config m;
    parlance_model_config_init(&m);
    m.id = "async";
    m.path = "fake:";
    AsyncResult r;
    CHECK_ST(parlance_engine_load_model_async(eng.e, &m, on_loaded, &r), PARLANCE_OK);
    for (int i = 0; i < 500 && r.calls.load() == 0; ++i) t::sleep_ms(2);
    CHECK_EQ(r.calls.load(), 1);
    CHECK_EQ(r.status.load(), PARLANCE_OK);
    parlance_session *s = t::open(eng.e, t::session_config("async"));
    parlance_session_close(s);

    // Errors detected up front: done is never called.
    AsyncResult r2;
    m.id = "missing";
    m.path = "definitely/missing/model.bin";
    CHECK_ST(parlance_engine_load_model_async(eng.e, &m, on_loaded, &r2), PARLANCE_ERR_MODEL_NOT_FOUND);
    m.id = "async";
    m.path = "fake:";
    CHECK_ST(parlance_engine_load_model_async(eng.e, &m, on_loaded, &r2), PARLANCE_ERR_MODEL_EXISTS);
    t::sleep_ms(50);
    CHECK_EQ(r2.calls.load(), 0);

    // An async load still in flight at destroy settles exactly once.
    AsyncResult r3;
    m.id = "late";
    m.path = "fake:";
    CHECK_ST(parlance_engine_load_model_async(eng.e, &m, on_loaded, &r3), PARLANCE_OK);
    eng.destroy();
    CHECK_EQ(r3.calls.load(), 1);
    CHECK(r3.status.load() == PARLANCE_OK || r3.status.load() == PARLANCE_ERR_SHUTDOWN);
}

void test_session_validation() {
    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    ec.max_sessions = 2;
    parlance_engine *e = nullptr;
    REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
    parlance_model_config m;
    parlance_model_config_init(&m);
    m.id = "m";
    m.path = "fake:";
    REQUIRE(parlance_engine_load_model(e, &m) == PARLANCE_OK);
    m.id = "en_only";
    m.path = "fake:multilingual=0";
    REQUIRE(parlance_engine_load_model(e, &m) == PARLANCE_OK);

    parlance_session *s = nullptr;
    parlance_session_config c = t::session_config();
    CHECK_ST(parlance_session_open(nullptr, &c, &s), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_open(e, nullptr, &s), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_open(e, &c, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);

    auto bad = [&](void (*mut)(parlance_session_config &), parlance_status want) {
        parlance_session_config x = t::session_config();
        mut(x);
        parlance_session *ss = nullptr;
        CHECK_ST(parlance_session_open(e, &x, &ss), want);
        CHECK(ss == nullptr);
    };
    bad([](parlance_session_config &x) { x.struct_size = 16; }, PARLANCE_ERR_INVALID_ARGUMENT);
    bad([](parlance_session_config &x) { x.model_id = nullptr; }, PARLANCE_ERR_INVALID_ARGUMENT);
    bad([](parlance_session_config &x) { x.model_id = "nope"; }, PARLANCE_ERR_MODEL_NOT_LOADED);
    bad([](parlance_session_config &x) { x.max_utterance_ms = 100; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.max_utterance_ms = 30000; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.input_sample_rate = 4000; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.input_sample_rate = 200000; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.languages = "en,xx"; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.languages = "en,de"; x.initial_language = "fr"; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.max_queued_events = 4; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.vad_mode = 9; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.quality = 3; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.overrun_policy = 2; }, PARLANCE_ERR_INVALID_CONFIG);
    bad([](parlance_session_config &x) { x.vad_threshold = 1.5f; }, PARLANCE_ERR_INVALID_CONFIG);
    // vad_mode SILERO without vad_model_path: the built-in model serves it;
    // builds without whisper.cpp have none.
    if (std::strstr(parlance_build_info(), "fake-only")) {
        bad([](parlance_session_config &x) { x.vad_mode = PARLANCE_VAD_SILERO; }, PARLANCE_ERR_UNSUPPORTED);
    } else {
        parlance_session_config x = t::session_config();
        x.vad_mode = PARLANCE_VAD_SILERO;
        parlance_session *ss = nullptr;
        CHECK_ST(parlance_session_open(e, &x, &ss), PARLANCE_OK);
        if (ss) parlance_session_close(ss);
    }
    bad([](parlance_session_config &x) { x.model_id = "en_only"; x.languages = "en,de"; }, PARLANCE_ERR_UNSUPPORTED);
    bad([](parlance_session_config &x) { x.context.vocabulary_count = 2; }, PARLANCE_ERR_INVALID_ARGUMENT);
    bad([](parlance_session_config &x) { x.context.preceding_text = "\xc3\x28"; }, PARLANCE_ERR_INVALID_ARGUMENT);
    bad([](parlance_session_config &x) { x.context.struct_size = 4; }, PARLANCE_ERR_INVALID_ARGUMENT);
    bad([](parlance_session_config &x) { x.context.vocabulary_boost = 50.0f; }, PARLANCE_ERR_INVALID_CONFIG);

    // English-only model with "en" is fine; nested context with struct_size 0 = empty.
    parlance_session_config ok = t::session_config("en_only");
    ok.languages = " EN ";
    ok.context.struct_size = 0;
    ok.context.vocabulary_count = 3; // ignored: struct_size 0 means "not initialised"
    s = t::open(e, ok);
    parlance_session *s2 = t::open(e, t::session_config());
    parlance_session *s3 = nullptr;
    CHECK_ST(parlance_session_open(e, &c, &s3), PARLANCE_ERR_TOO_MANY_SESSIONS);
    parlance_session_close(s2);
    s2 = t::open(e, t::session_config());

    // Push/poll argument checks.
    CHECK_ST(parlance_session_push_audio(nullptr, nullptr, 0), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_push_audio(s, nullptr, 10), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_push_audio(s, nullptr, 0), PARLANCE_OK);
    CHECK_ST(parlance_session_push_audio_i16(s, nullptr, 3), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_poll(s, 0, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    parlance_event *ev = reinterpret_cast<parlance_event *>(0x1);
    CHECK_ST(parlance_session_poll(nullptr, 0, &ev), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK(ev == nullptr);
    CHECK_ST(parlance_session_poll(s, 0, &ev), PARLANCE_OK);
    CHECK(ev == nullptr);
    CHECK_ST(parlance_session_set_context(s, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    parlance_context ctx;
    parlance_context_init(&ctx);
    const char *vocab[] = {"Kubernetes", "  ", "PostgreSQL"};
    ctx.vocabulary = vocab;
    ctx.vocabulary_count = 3;
    ctx.vocabulary_boost = -1.0f;
    ctx.preceding_text = "Hello there,";
    CHECK_ST(parlance_session_set_context(s, &ctx), PARLANCE_OK);
    const char *bad_vocab[] = {"ok", nullptr};
    ctx.vocabulary = bad_vocab;
    ctx.vocabulary_count = 2;
    CHECK_ST(parlance_session_set_context(s, &ctx), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_set_notify(nullptr, nullptr, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_finish(nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_reset(nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_cancel(nullptr), PARLANCE_ERR_INVALID_ARGUMENT);

    // Level out-struct: exactly sizeof (0 is rejected).
    parlance_level lv;
    std::memset(&lv, 0, sizeof(lv));
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_ERR_INVALID_ARGUMENT);
    lv.struct_size = sizeof(lv);
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK_EQ(lv.struct_size, sizeof(lv));
    CHECK_EQ(lv.state, PARLANCE_STATE_LISTENING);
    CHECK_ST(parlance_session_get_level(s, nullptr), PARLANCE_ERR_INVALID_ARGUMENT);
    CHECK_ST(parlance_session_get_level(nullptr, &lv), PARLANCE_ERR_INVALID_ARGUMENT);

    // Stats out-struct.
    parlance_engine_stats st;
    std::memset(&st, 0, sizeof(st));
    CHECK_ST(parlance_engine_get_stats(e, &st), PARLANCE_ERR_INVALID_ARGUMENT);
    st.struct_size = sizeof(st);
    CHECK_ST(parlance_engine_get_stats(e, &st), PARLANCE_OK);
    CHECK_EQ(st.struct_size, sizeof(st));
    CHECK_EQ(st.sessions_open, 2u);
    CHECK_EQ(st.models_loaded, 2u);
    CHECK_ST(parlance_engine_get_stats(nullptr, &st), PARLANCE_ERR_INVALID_ARGUMENT);

    parlance_session_close(s);
    parlance_session_close(s2);
    parlance_session_close(nullptr);
    parlance_event_free(nullptr);
    parlance_engine_destroy(e);
}

void test_reject_overrun() {
    // The Rust crate's expectation: 3 s into max_buffered_audio_ms = 2000 under REJECT.
    t::Engine eng;
    eng.load("m", "fake:");
    parlance_session_config c = t::session_config();
    c.max_buffered_audio_ms = 2000;
    c.overrun_policy = PARLANCE_OVERRUN_REJECT;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(3.0);
    CHECK_ST(parlance_session_push_audio(s, a.data(), a.size()), PARLANCE_ERR_OVERRUN);
    parlance_level lv;
    lv.struct_size = sizeof(lv);
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK_EQ(lv.audio_ms, 0u); // nothing was taken
    CHECK_ST(parlance_session_push_audio(s, a.data(), 16000), PARLANCE_OK);
    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
    CHECK_EQ(lv.audio_ms, 1000u);
    parlance_session_close(s);
}

void test_budget() {
    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    ec.memory_budget_bytes = 1 << 20; // 1 MiB: not enough for one session's buffers
    parlance_engine *e = nullptr;
    REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
    parlance_model_config m;
    parlance_model_config_init(&m);
    m.id = "m";
    m.path = "fake:";
    CHECK_ST(parlance_engine_load_model(e, &m), PARLANCE_OK); // fake weights account 0
    parlance_session_config c = t::session_config();
    parlance_session *s = nullptr;
    CHECK_ST(parlance_session_open(e, &c, &s), PARLANCE_ERR_BUDGET_EXCEEDED);
    parlance_engine_stats st;
    st.struct_size = sizeof(st);
    CHECK_ST(parlance_engine_get_stats(e, &st), PARLANCE_OK);
    CHECK_EQ(st.memory_budget_bytes, uint64_t(1 << 20));
    CHECK(st.memory_bytes <= st.memory_budget_bytes);
    parlance_engine_destroy(e);
}

} // namespace

int main() {
    test_strings();
    test_init_defaults();
    test_engine_create_validation();
    test_logging();
    test_models();
    test_async_load();
    test_session_validation();
    test_reject_overrun();
    test_budget();
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.engines, 0);
    CHECK_EQ(c.events, 0);
    CHECK_EQ(c.jobs, 0);
    CHECK_EQ(c.models, 0);
    CHECK_EQ(c.handles, 0);
    return t::finish("test_api");
}
