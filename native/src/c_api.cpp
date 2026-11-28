// Every exported function: validate -> call into the Engine/Session ->
// translate exceptions into statuses. Nothing throws across this boundary.
#include "parlance.h"

#include "backend.h"
#include "common.h"
#include "debug.h"
#include "engine.h"
#include "languages.h"
#include "session.h"
#include "sysinfo.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>

struct parlance_engine {
    std::shared_ptr<parlance::Engine> impl;
};
struct parlance_session {
    std::shared_ptr<parlance::Session> impl;
};

using namespace parlance;

namespace {

parlance_status report(parlance_status st, const char *msg) {
    if (st != PARLANCE_OK) set_last_error(msg);
    return st;
}

template <typename F>
parlance_status guarded(F &&fn) noexcept {
    try {
        return fn();
    } catch (const Error &e) {
        set_last_error(e.what());
        return e.status();
    } catch (const std::bad_alloc &) {
        set_last_error("out of memory");
        return PARLANCE_ERR_OUT_OF_MEMORY;
    } catch (const std::exception &e) {
        set_last_error(std::string("internal error: ") + e.what());
        return PARLANCE_ERR_INTERNAL;
    } catch (...) {
        set_last_error("internal error (unknown exception)");
        return PARLANCE_ERR_INTERNAL;
    }
}

std::atomic<uint64_t> g_context_ids{1};

// ABI v1 is the first released layout. Public structs have no implicit
// padding (explicit reserved_ fields), so sizeof is the end of the last field;
// fields are only ever appended, and every release that appends fields adds
// its size to released_size_ok (common.h) and a line here.
#define PARLANCE_ASSERT_LAYOUT(T, last, size)                                              \
    static_assert(sizeof(T) == (size), #T ": size changed (append-only: add a released size)"); \
    static_assert(offsetof(T, last) + sizeof(((T *)nullptr)->last) == sizeof(T), #T ": implicit trailing padding")
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFull
PARLANCE_ASSERT_LAYOUT(parlance_engine_config, reserved_, 64);
PARLANCE_ASSERT_LAYOUT(parlance_engine_stats, decode_ms_total, 64);
PARLANCE_ASSERT_LAYOUT(parlance_model_config, path, 24);
PARLANCE_ASSERT_LAYOUT(parlance_model_info, reserved_, 160);
PARLANCE_ASSERT_LAYOUT(parlance_context, reserved_, 32);
PARLANCE_ASSERT_LAYOUT(parlance_session_config, endpoint_open_silence_ms, 144);
PARLANCE_ASSERT_LAYOUT(parlance_word, flags, 24);
PARLANCE_ASSERT_LAYOUT(parlance_event, word_originals, 160); // pass 8 appended command..word_originals (was 120)
PARLANCE_ASSERT_LAYOUT(parlance_level, audio_ms, 64);
#endif

template <typename T>
void check_size(uint32_t struct_size, const char *name, bool out_struct = false) {
    if (!released_size_ok<T>(struct_size))
        fail(PARLANCE_ERR_INVALID_ARGUMENT, std::string(name) + ".struct_size " + std::to_string(struct_size) +
                                                " is not a released size of this struct (ABI v1: " +
                                                std::to_string(sizeof(T)) + "); " + (out_struct ? std::string("set struct_size = sizeof") : std::string("initialise it with ") + name + "_init"));
}

// Default message for a status returned without its own detail.
const char *status_detail(parlance_status st) {
    switch (st) {
    case PARLANCE_ERR_SHUTDOWN: return "the engine has been destroyed";
    case PARLANCE_ERR_CANCELLED: return "the session was woken (parlance_session_wake) or closed";
    case PARLANCE_ERR_MODEL_NOT_LOADED: return "no model is loaded under this id";
    case PARLANCE_ERR_MODEL_IN_USE: return "the model is used by an open session";
    case PARLANCE_ERR_OUT_OF_MEMORY: return "out of memory";
    case PARLANCE_ERR_INVALID_STATE: return "the session is not in a state that allows this call";
    default: return parlance_status_string(st);
    }
}
parlance_status report_status(parlance_status st) { return report(st, status_detail(st)); }

constexpr uint32_t kDefaultCommitPauseMs = 300;
constexpr uint32_t kDefaultCommitMinSpeechMs = 2000;
constexpr uint32_t kDefaultEndpointOpenMs = 1000; // endpoint while the text is mid-sentence (pass 6)

constexpr size_t kMaxVocabulary = 1000;
constexpr size_t kMaxTermBytes = 256;
constexpr size_t kPrecedingTailBytes = 2048;
constexpr float kDefaultBoost = 2.0f;

std::shared_ptr<const ContextSnapshot> parse_context(const parlance_context *in, bool allow_zero_size) {
    auto snap = std::make_shared<ContextSnapshot>();
    snap->id = g_context_ids.fetch_add(1);
    snap->boost = kDefaultBoost;
    if (!in) return snap;
    if (in->struct_size == 0 && allow_zero_size) return snap; // nested, never initialised: empty
    parlance_context c;
    parlance_context_init(&c);
    check_size<parlance_context>(in->struct_size, "parlance_context");
    copy_versioned(in, c);
    if (c.preceding_text) {
        std::string t = copy_utf8_arg(c.preceding_text, "context.preceding_text");
        if (t.size() > kPrecedingTailBytes) {
            size_t cut = utf8_floor(t, t.size() - kPrecedingTailBytes);
            // Prefer to start at a word boundary.
            size_t sp = t.find(' ', cut);
            if (sp != std::string::npos && sp < cut + 64) cut = sp + 1;
            t = t.substr(cut);
        }
        snap->preceding_tail = trim_ws(t);
    }
    if (c.vocabulary_count > 0) {
        if (!c.vocabulary) fail(PARLANCE_ERR_INVALID_ARGUMENT, "context.vocabulary is NULL but vocabulary_count > 0");
        if (c.vocabulary_count > kMaxVocabulary)
            fail(PARLANCE_ERR_INVALID_CONFIG, "context.vocabulary_count exceeds " + std::to_string(kMaxVocabulary));
        for (uint32_t i = 0; i < c.vocabulary_count; ++i) {
            if (!c.vocabulary[i]) fail(PARLANCE_ERR_INVALID_ARGUMENT, "context.vocabulary[" + std::to_string(i) + "] is NULL");
            std::string term = trim_ws(copy_utf8_arg(c.vocabulary[i], "context.vocabulary term"));
            if (term.empty()) continue;
            if (term.size() > kMaxTermBytes)
                fail(PARLANCE_ERR_INVALID_CONFIG, "context.vocabulary term longer than " + std::to_string(kMaxTermBytes) + " bytes");
            snap->vocab.push_back(std::move(term));
        }
    }
    if (!std::isfinite(c.vocabulary_boost) || c.vocabulary_boost > 20.0f)
        fail(PARLANCE_ERR_INVALID_CONFIG, "context.vocabulary_boost must be finite and <= 20");
    if (c.vocabulary_boost > 0) snap->boost = c.vocabulary_boost;
    else if (c.vocabulary_boost < 0) snap->boost = 0; // prompt-only biasing
    return snap;
}

void parse_session_config(const parlance_session_config &c, SessionConfig &out) {
    auto range = [](const char *name, uint64_t v, uint64_t lo, uint64_t hi) {
        if (v < lo || v > hi)
            fail(PARLANCE_ERR_INVALID_CONFIG, std::string(name) + " = " + std::to_string(v) + " is out of range [" +
                                                  std::to_string(lo) + ", " + std::to_string(hi) + "]");
    };
    out.input_rate = c.input_sample_rate ? c.input_sample_rate : 16000;
    range("input_sample_rate", out.input_rate, 8000, 192000);
    if (!c.model_id) fail(PARLANCE_ERR_INVALID_ARGUMENT, "model_id is NULL");
    out.model_id = copy_utf8_arg(c.model_id, "model_id");
    out.languages = parse_language_list(c.languages);
    if (c.initial_language && c.initial_language[0]) {
        std::string il = trim_ws(copy_utf8_arg(c.initial_language, "initial_language"));
        for (auto &ch : il) ch = static_cast<char>((ch >= 'A' && ch <= 'Z') ? ch + 32 : ch);
        bool found = false;
        for (const auto &l : out.languages) found = found || l == il;
        if (!found) fail(PARLANCE_ERR_INVALID_CONFIG, "initial_language '" + il + "' is not in languages");
        out.initial_language = il;
    } else {
        out.initial_language = out.languages.front();
    }
    out.partials = c.partials != 0;
    out.partial_interval_ms = c.partial_interval_ms ? c.partial_interval_ms : 300;
    range("partial_interval_ms", out.partial_interval_ms, 50, 10000);
    out.endpoint_silence_ms = c.endpoint_silence_ms ? c.endpoint_silence_ms : 650;
    range("endpoint_silence_ms", out.endpoint_silence_ms, 100, 10000);
    out.min_speech_ms = c.min_speech_ms ? c.min_speech_ms : 160;
    range("min_speech_ms", out.min_speech_ms, 20, 5000);
    out.pre_roll_ms = c.pre_roll_ms ? c.pre_roll_ms : 240;
    range("pre_roll_ms", out.pre_roll_ms, 0, 2000);
    out.max_utterance_ms = c.max_utterance_ms ? c.max_utterance_ms : 24000;
    range("max_utterance_ms", out.max_utterance_ms, 2000, 28000);
    range("vad_mode", static_cast<uint32_t>(c.vad_mode), PARLANCE_VAD_AUTO, PARLANCE_VAD_OFF);
    out.vad_mode = c.vad_mode;
    if (!std::isfinite(c.vad_threshold) || c.vad_threshold < 0.0f || c.vad_threshold >= 1.0f)
        fail(PARLANCE_ERR_INVALID_CONFIG, "vad_threshold must be in [0, 1) (0 = default)");
    out.vad_threshold = c.vad_threshold > 0 ? c.vad_threshold : 0.5f;
    range("quality", static_cast<uint32_t>(c.quality), PARLANCE_QUALITY_FAST, PARLANCE_QUALITY_ACCURATE);
    out.quality = c.quality;
    out.word_details = c.word_details != 0;
    out.suppress_hallucinations = c.suppress_hallucinations != 0;
    out.max_buffered_audio_ms = c.max_buffered_audio_ms ? c.max_buffered_audio_ms : 30000;
    range("max_buffered_audio_ms", out.max_buffered_audio_ms, 100, 600000);
    range("overrun_policy", static_cast<uint32_t>(c.overrun_policy), PARLANCE_OVERRUN_REJECT,
          PARLANCE_OVERRUN_DROP_OLDEST);
    out.overrun_policy = c.overrun_policy;
    out.max_queued_events = c.max_queued_events ? c.max_queued_events : 64;
    range("max_queued_events", out.max_queued_events, 8, 65536);
    // Appended fields (defaults when the caller's struct predates them).
    if (c.partial_model_id && c.partial_model_id[0]) out.partial_model_id = copy_utf8_arg(c.partial_model_id, "partial_model_id");
    else out.partial_model_id = out.model_id;
    // Pause commits are opt-in: 0 and PARLANCE_COMMIT_OFF both mean off (the
    // max_utterance_ms cut still commits). Measured: on full FLEURS sets they
    // cost 2-3 WER points with turbo/medium (README "Measurements").
    if (c.commit_pause_ms == 0 || c.commit_pause_ms == PARLANCE_COMMIT_OFF) {
        out.commits = false;
        out.commit_pause_ms = kDefaultCommitPauseMs;
    } else {
        range("commit_pause_ms", c.commit_pause_ms, 100, out.endpoint_silence_ms - 1);
        out.commits = true;
        out.commit_pause_ms = c.commit_pause_ms;
    }
    out.commit_min_speech_ms = c.commit_min_speech_ms ? c.commit_min_speech_ms : kDefaultCommitMinSpeechMs;
    range("commit_min_speech_ms", out.commit_min_speech_ms, 500, 20000);
    if (c.endpoint_open_silence_ms == PARLANCE_ENDPOINT_OPEN_OFF) {
        out.endpoint_open_ms = out.endpoint_silence_ms;
    } else {
        out.endpoint_open_ms = c.endpoint_open_silence_ms ? c.endpoint_open_silence_ms
                                                          : std::max<uint32_t>(kDefaultEndpointOpenMs, out.endpoint_silence_ms);
        range("endpoint_open_silence_ms", out.endpoint_open_ms, out.endpoint_silence_ms, 10000);
    }
    if (c.cleanup == 0) {
        out.cleanup = PARLANCE_CLEANUP_DEFAULT;
    } else if (c.cleanup == PARLANCE_CLEANUP_OFF) {
        out.cleanup = 0;
    } else {
        const uint32_t known = PARLANCE_CLEANUP_FILLERS | PARLANCE_CLEANUP_REPEATS | PARLANCE_CLEANUP_HYGIENE |
                               PARLANCE_CLEANUP_SELF_CORRECTION | PARLANCE_CLEANUP_SPOKEN_PUNCTUATION |
                               PARLANCE_CLEANUP_NUMBERS | PARLANCE_CLEANUP_SPOKEN_SYMBOLS | PARLANCE_CLEANUP_COMMANDS;
        if (c.cleanup & ~known) fail(PARLANCE_ERR_INVALID_CONFIG, "cleanup has unknown bits");
        out.cleanup = c.cleanup;
    }
}

const char *build_info_string() {
    static std::string info;
    static std::once_flag once;
    std::call_once(once, [] {
        std::string s = "parlance " PARLANCE_VERSION_STRING "; abi " + std::to_string(PARLANCE_ABI_VERSION) + "; ";
#if PARLANCE_HAVE_WHISPER
        s += "backend whisper.cpp 1.9.6 (" + std::string(PARLANCE_WHISPER_COMMIT_STR).substr(0, 8) + "); ";
#if PARLANCE_HAVE_PARAKEET
        s += "backend parakeet-tdt (whisper.cpp 1.9.6 parakeet, vendored); ";
#endif
#else
        s += "backend fake-only (PARLANCE_WHISPER=OFF); ";
#endif
        s += "x86 baseline " PARLANCE_X86_BASELINE_NAME "; gpu " PARLANCE_GPU_NAME "; ";
#if defined(_MSC_VER)
        s += "compiler msvc " + std::to_string(_MSC_VER) + "; ";
#elif defined(__clang__)
        s += "compiler clang " + std::to_string(__clang_major__) + "." + std::to_string(__clang_minor__) + "; ";
#elif defined(__GNUC__)
        s += "compiler gcc " + std::to_string(__GNUC__) + "." + std::to_string(__GNUC_MINOR__) + "; ";
#endif
        s += "system: ";
        s += whisper_backend_system_info();
        while (!s.empty() && (s.back() == ' ' || s.back() == '|')) s.pop_back();
        info = s;
    });
    return info.c_str();
}

} // namespace

// ------------------------------------------------------------------ misc ---

extern "C" {

PARLANCE_API const char *parlance_status_string(parlance_status status) {
    switch (status) {
    case PARLANCE_OK: return "ok";
    case PARLANCE_ERR_INVALID_ARGUMENT: return "invalid argument";
    case PARLANCE_ERR_INVALID_CONFIG: return "invalid config";
    case PARLANCE_ERR_INVALID_STATE: return "invalid state";
    case PARLANCE_ERR_UNSUPPORTED: return "unsupported";
    case PARLANCE_ERR_MODEL_NOT_FOUND: return "model not found";
    case PARLANCE_ERR_MODEL_INVALID: return "model invalid";
    case PARLANCE_ERR_MODEL_NOT_LOADED: return "model not loaded";
    case PARLANCE_ERR_MODEL_EXISTS: return "model exists";
    case PARLANCE_ERR_MODEL_IN_USE: return "model in use";
    case PARLANCE_ERR_OUT_OF_MEMORY: return "out of memory";
    case PARLANCE_ERR_BUDGET_EXCEEDED: return "memory budget exceeded";
    case PARLANCE_ERR_TOO_MANY_SESSIONS: return "too many sessions";
    case PARLANCE_ERR_OVERRUN: return "overrun";
    case PARLANCE_ERR_CANCELLED: return "cancelled";
    case PARLANCE_ERR_SHUTDOWN: return "shutdown";
    case PARLANCE_ERR_BACKEND: return "backend error";
    case PARLANCE_ERR_INTERNAL: return "internal error";
    default: return "unknown status";
    }
}

PARLANCE_API const char *parlance_last_error_message(void) { return last_error(); }
PARLANCE_API uint32_t parlance_abi_version(void) { return PARLANCE_ABI_VERSION; }
PARLANCE_API const char *parlance_version_string(void) { return PARLANCE_VERSION_STRING; }

PARLANCE_API const char *parlance_build_info(void) {
    try {
        return build_info_string();
    } catch (...) {
        return "parlance " PARLANCE_VERSION_STRING;
    }
}

// ---------------------------------------------------------------- engine ---

} // extern "C"

namespace {
// The *_init_sized protocol: defaults are built in a full local struct and at
// most struct_size bytes of it are written; struct_size is set to what the
// caller passed (so the caller's own header decides how much is written).
template <typename T>
void init_sized(T *out, size_t struct_size, const T &defaults) {
    if (!out || struct_size < sizeof(uint32_t)) return;
    const size_t n = struct_size < sizeof(T) ? struct_size : sizeof(T);
    std::memcpy(static_cast<void *>(out), &defaults, n);
    if (struct_size > sizeof(T)) std::memset(reinterpret_cast<char *>(out) + sizeof(T), 0, struct_size - sizeof(T));
    out->struct_size = static_cast<uint32_t>(struct_size);
}
parlance_engine_config engine_config_defaults() {
    parlance_engine_config c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    c.gpu = PARLANCE_GPU_AUTO;
    c.log_level = PARLANCE_LOG_WARN;
    return c;
}
parlance_model_config model_config_defaults() {
    parlance_model_config c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    return c;
}
parlance_context context_defaults() {
    parlance_context c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    return c;
}
parlance_session_config session_config_defaults() {
    parlance_session_config c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    c.partials = 1;
    c.quality = PARLANCE_QUALITY_BALANCED;
    c.suppress_hallucinations = 1;
    c.context = context_defaults();
    return c;
}
} // namespace

extern "C" {

PARLANCE_API void parlance_engine_config_init_sized(parlance_engine_config *config, size_t struct_size) {
    init_sized(config, struct_size, engine_config_defaults());
}

PARLANCE_API parlance_status parlance_engine_create(const parlance_engine_config *config, parlance_engine **out_engine) {
    return guarded([&]() -> parlance_status {
        if (!out_engine) return report(PARLANCE_ERR_INVALID_ARGUMENT, "out_engine is NULL");
        *out_engine = nullptr;
        if (!config) return report(PARLANCE_ERR_INVALID_ARGUMENT, "config is NULL");
        parlance_engine_config c = engine_config_defaults();
        check_size<parlance_engine_config>(config->struct_size, "parlance_engine_config");
        copy_versioned(config, c);
        EngineConfig ec;
        if (c.num_threads > 64) return report(PARLANCE_ERR_INVALID_CONFIG, "num_threads must be <= 64");
        // All physical cores, at most 8; on a hybrid CPU the performance cores
        // when there are enough of them (see default_compute_threads). This is
        // safe since the ggml barrier patch (native/patches/ggml): before it,
        // an oversubscribed machine made a decode stall for over a minute; with
        // it two processes at 8 threads each on 8 cores take about 3x as long
        // as one alone.
        ec.num_threads = c.num_threads
                             ? c.num_threads
                             : static_cast<uint32_t>(default_compute_threads(physical_cores(), performance_cores(), 8));
        if (c.max_parallel_decodes > 8) return report(PARLANCE_ERR_INVALID_CONFIG, "max_parallel_decodes must be <= 8");
        ec.max_parallel_decodes = c.max_parallel_decodes ? c.max_parallel_decodes : 1;
        if (c.max_sessions > 4096) return report(PARLANCE_ERR_INVALID_CONFIG, "max_sessions must be <= 4096");
        ec.max_sessions = c.max_sessions ? c.max_sessions : 16;
        ec.memory_budget_bytes = c.memory_budget_bytes;
        if (c.gpu != PARLANCE_GPU_OFF && c.gpu != PARLANCE_GPU_AUTO)
            return report(PARLANCE_ERR_INVALID_CONFIG, "gpu must be PARLANCE_GPU_OFF or PARLANCE_GPU_AUTO");
        ec.gpu = c.gpu;
        if (c.gpu_device < 0) return report(PARLANCE_ERR_INVALID_CONFIG, "gpu_device must be >= 0");
        ec.gpu_device = c.gpu_device;
        if (c.log_level < PARLANCE_LOG_OFF || c.log_level > PARLANCE_LOG_DEBUG)
            return report(PARLANCE_ERR_INVALID_CONFIG, "log_level must be PARLANCE_LOG_OFF..PARLANCE_LOG_DEBUG");
        if (c.vad_model_path && c.vad_model_path[0])
            ec.vad_model_path = copy_utf8_arg(c.vad_model_path, "vad_model_path");
        auto e = std::make_shared<Engine>(ec, c.log_fn, c.log_user, c.log_fn ? c.log_level : PARLANCE_LOG_OFF);
        e->start();
        auto *h = new parlance_engine{e};
        live_counters().handles++;
        *out_engine = h;
        return PARLANCE_OK;
    });
}

PARLANCE_API void parlance_engine_destroy(parlance_engine *engine) {
    if (!engine) return;
    try {
        engine->impl->destroy();
    } catch (...) {
    }
    delete engine;
    live_counters().handles--;
}

PARLANCE_API parlance_status parlance_engine_get_stats(parlance_engine *engine, parlance_engine_stats *out_stats) {
    return guarded([&]() -> parlance_status {
        if (!engine || !out_stats) return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
        check_size<parlance_engine_stats>(out_stats->struct_size, "parlance_engine_stats", true);
        parlance_engine_stats st;
        std::memset(&st, 0, sizeof(st));
        parlance_status rc = engine->impl->stats(st);
        write_versioned(out_stats, st);
        return report_status(rc);
    });
}

// ---------------------------------------------------------------- models ---

PARLANCE_API void parlance_model_config_init_sized(parlance_model_config *config, size_t struct_size) {
    init_sized(config, struct_size, model_config_defaults());
}


namespace {
void parse_model_config(const parlance_model_config *config, std::string &id, std::string &path, uint32_t &flags) {
    if (!config) fail(PARLANCE_ERR_INVALID_ARGUMENT, "config is NULL");
    parlance_model_config c = model_config_defaults();
    check_size<parlance_model_config>(config->struct_size, "parlance_model_config");
    copy_versioned(config, c);
    if (!c.id) fail(PARLANCE_ERR_INVALID_ARGUMENT, "model id is NULL");
    if (!c.path) fail(PARLANCE_ERR_INVALID_ARGUMENT, "model path is NULL");
    id = copy_utf8_arg(c.id, "model id");
    if (id.empty() || id.size() > 63) fail(PARLANCE_ERR_INVALID_ARGUMENT, "model id must be 1..63 bytes");
    path = copy_utf8_arg(c.path, "model path");
    if (path.empty()) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "model path is empty");
    if (c.flags & ~PARLANCE_MODEL_FLAG_WARMUP) fail(PARLANCE_ERR_INVALID_CONFIG, "unknown model flags");
    flags = c.flags;
}
} // namespace

PARLANCE_API parlance_status parlance_engine_load_model(parlance_engine *engine, const parlance_model_config *config) {
    return guarded([&]() -> parlance_status {
        if (!engine) return report(PARLANCE_ERR_INVALID_ARGUMENT, "engine is NULL");
        std::string id, path;
        uint32_t flags = 0;
        parse_model_config(config, id, path, flags);
        if (engine->impl->is_shutdown()) return report(PARLANCE_ERR_SHUTDOWN, "the engine has been destroyed");
        return engine->impl->load_model(id, path, flags);
    });
}

PARLANCE_API parlance_status parlance_engine_load_model_async(parlance_engine *engine,
                                                              const parlance_model_config *config,
                                                              parlance_load_fn done, void *user) {
    return guarded([&]() -> parlance_status {
        if (!engine) return report(PARLANCE_ERR_INVALID_ARGUMENT, "engine is NULL");
        std::string id, path;
        uint32_t flags = 0;
        parse_model_config(config, id, path, flags);
        if (engine->impl->is_shutdown()) return report(PARLANCE_ERR_SHUTDOWN, "the engine has been destroyed");
        return engine->impl->load_model_async(id, path, flags, done, user);
    });
}

PARLANCE_API parlance_status parlance_engine_unload_model(parlance_engine *engine, const char *id) {
    return guarded([&]() -> parlance_status {
        if (!engine || !id) return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
        std::string sid = copy_utf8_arg(id, "model id");
        return report_status(engine->impl->unload_model(sid));
    });
}

PARLANCE_API parlance_status parlance_engine_get_model_info(parlance_engine *engine, const char *id,
                                                            parlance_model_info *out_info) {
    return guarded([&]() -> parlance_status {
        if (!engine || !id || !out_info) return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
        check_size<parlance_model_info>(out_info->struct_size, "parlance_model_info", true);
        std::string sid = copy_utf8_arg(id, "model id");
        parlance_model_info info;
        std::memset(&info, 0, sizeof(info));
        parlance_status rc = engine->impl->model_info(sid, info);
        if (rc == PARLANCE_ERR_MODEL_NOT_LOADED) return report(rc, ("no model is loaded under id '" + sid + "'").c_str());
        if (rc != PARLANCE_OK) return report_status(rc);
        write_versioned(out_info, info);
        return PARLANCE_OK;
    });
}

// -------------------------------------------------------------- sessions ---

PARLANCE_API void parlance_context_init_sized(parlance_context *context, size_t struct_size) {
    init_sized(context, struct_size, context_defaults());
}

PARLANCE_API void parlance_session_config_init_sized(parlance_session_config *config, size_t struct_size) {
    init_sized(config, struct_size, session_config_defaults());
}

PARLANCE_API parlance_status parlance_session_open(parlance_engine *engine, const parlance_session_config *config,
                                                   parlance_session **out_session) {
    return guarded([&]() -> parlance_status {
        if (!out_session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "out_session is NULL");
        *out_session = nullptr;
        if (!engine || !config) return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
        parlance_session_config c = session_config_defaults();
        check_size<parlance_session_config>(config->struct_size, "parlance_session_config");
        copy_versioned(config, c);
        SessionConfig sc;
        parse_session_config(c, sc);
        auto ctx = parse_context(&c.context, true);
        std::shared_ptr<Session> s;
        parlance_status rc = engine->impl->open_session(std::move(sc), std::move(ctx), s);
        if (rc != PARLANCE_OK) return report_status(rc);
        auto *h = new parlance_session{s};
        live_counters().handles++;
        *out_session = h;
        return PARLANCE_OK;
    });
}

PARLANCE_API void parlance_session_close(parlance_session *session) {
    if (!session) return;
    // The object outlives the handle: a poll parked on another thread and the
    // frame of a hook calling close both hold their own references.
    std::shared_ptr<Session> keep = std::move(session->impl);
    delete session;
    live_counters().handles--;
    try {
        keep->close();
    } catch (...) {
    }
}

PARLANCE_API parlance_status parlance_session_wake(parlance_session *session) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        std::shared_ptr<Session>(session->impl)->wake();
        return PARLANCE_OK;
    });
}

PARLANCE_API parlance_status parlance_session_push_audio(parlance_session *session, const float *samples,
                                                         size_t sample_count) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        if (!samples && sample_count > 0) return report(PARLANCE_ERR_INVALID_ARGUMENT, "samples is NULL");
        parlance_status rc = std::shared_ptr<Session>(session->impl)->push(samples, sample_count, nullptr);
        if (rc == PARLANCE_ERR_OVERRUN) return report(rc, "input buffer full (max_buffered_audio_ms); nothing was taken");
        if (rc == PARLANCE_ERR_INVALID_STATE) return report(rc, "session does not accept audio (finished or cancelled; call reset)");
        return report_status(rc);
    });
}

PARLANCE_API parlance_status parlance_session_push_audio_i16(parlance_session *session, const int16_t *samples,
                                                             size_t sample_count) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        if (!samples && sample_count > 0) return report(PARLANCE_ERR_INVALID_ARGUMENT, "samples is NULL");
        parlance_status rc = std::shared_ptr<Session>(session->impl)->push(nullptr, sample_count, samples);
        if (rc == PARLANCE_ERR_OVERRUN) return report(rc, "input buffer full (max_buffered_audio_ms); nothing was taken");
        if (rc == PARLANCE_ERR_INVALID_STATE) return report(rc, "session does not accept audio (finished or cancelled; call reset)");
        return report_status(rc);
    });
}

PARLANCE_API parlance_status parlance_session_finish(parlance_session *session) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        parlance_status rc = std::shared_ptr<Session>(session->impl)->finish();
        if (rc == PARLANCE_ERR_INVALID_STATE) return report(rc, "finish() already called, or session cancelled");
        return report_status(rc);
    });
}

PARLANCE_API parlance_status parlance_session_flush(parlance_session *session) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        parlance_status rc = std::shared_ptr<Session>(session->impl)->flush();
        if (rc == PARLANCE_ERR_INVALID_STATE) return report(rc, "session does not accept audio (finished or cancelled; call reset)");
        if (rc == PARLANCE_ERR_OVERRUN) return report(rc, "too many flushes are pending; poll their FLUSHED events first");
        return report_status(rc);
    });
}

PARLANCE_API parlance_status parlance_session_reset(parlance_session *session) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->reset());
    });
}

PARLANCE_API parlance_status parlance_session_cancel(parlance_session *session) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->cancel());
    });
}

PARLANCE_API parlance_status parlance_session_set_context(parlance_session *session, const parlance_context *context) {
    return guarded([&]() -> parlance_status {
        if (!session || !context) return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
        auto ctx = parse_context(context, false);
        return report_status(std::shared_ptr<Session>(session->impl)->set_context(std::move(ctx)));
    });
}

PARLANCE_API parlance_status parlance_session_poll(parlance_session *session, uint32_t timeout_ms,
                                                   parlance_event **out_event) {
    return guarded([&]() -> parlance_status {
        if (!out_event) return report(PARLANCE_ERR_INVALID_ARGUMENT, "out_event is NULL");
        *out_event = nullptr;
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->poll(timeout_ms, out_event));
    });
}

PARLANCE_API void parlance_event_free(parlance_event *event) { free_event(event); }

PARLANCE_API parlance_status parlance_session_set_notify(parlance_session *session, parlance_notify_fn fn, void *user) {
    return guarded([&]() -> parlance_status {
        if (!session) return report(PARLANCE_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->set_notify(fn, user));
    });
}

PARLANCE_API parlance_status parlance_session_get_level(parlance_session *session, parlance_level *out_level) {
    if (!session || !out_level) return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
    if (!released_size_ok<parlance_level>(out_level->struct_size))
        return report(PARLANCE_ERR_INVALID_ARGUMENT,
                      "parlance_level.struct_size is not a released size of this struct; set it to sizeof(parlance_level)");
    // Wait-free path: no allocation, no locks, cannot throw.
    parlance_status rc = std::shared_ptr<Session>(session->impl)->get_level(out_level);
    if (rc != PARLANCE_OK) set_last_error(status_detail(rc));
    return rc;
}

// ----------------------------------------------------------- diagnostics ---

parlance_status parlance_debug_detect_language(parlance_engine *engine, const char *model_id, const float *pcm16k,
                                               size_t n_samples, const char *languages, int audio_ctx,
                                               char *out_lang, float *out_p, double *out_ms) {
    return guarded([&]() -> parlance_status {
        if (!engine || !model_id || !pcm16k || !out_lang || !out_p || !out_ms)
            return report(PARLANCE_ERR_INVALID_ARGUMENT, "NULL argument");
        auto be = engine->impl->find_backend(model_id);
        if (!be) return report(PARLANCE_ERR_MODEL_NOT_LOADED, "no such model");
        DetectParams dp;
        dp.samples = pcm16k;
        dp.n_samples = n_samples;
        dp.candidates = parse_language_list(languages);
        dp.audio_ctx = audio_ctx;
        dp.n_threads = static_cast<int>(engine->impl->compute_threads());
        DetectOutput out;
        be->detect_language(dp, out);
        if (out.failed || out.probs.empty()) return report(PARLANCE_ERR_BACKEND, "language detection failed");
        auto best = out.probs.front();
        for (const auto &p : out.probs)
            if (p.second > best.second) best = p;
        std::snprintf(out_lang, 8, "%s", best.first.c_str());
        *out_p = best.second;
        *out_ms = out.ms;
        return PARLANCE_OK;
    });
}

} // extern "C"
