// Every exported function: validate -> call into the Engine/Session ->
// translate exceptions into statuses. Nothing throws across this boundary.
#include "vocaret.h"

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

struct vocaret_engine {
    std::shared_ptr<vocaret::Engine> impl;
};
struct vocaret_session {
    std::shared_ptr<vocaret::Session> impl;
};

using namespace vocaret;

namespace {

vocaret_status report(vocaret_status st, const char *msg) {
    if (st != VOCARET_OK) set_last_error(msg);
    return st;
}

template <typename F>
vocaret_status guarded(F &&fn) noexcept {
    try {
        return fn();
    } catch (const Error &e) {
        set_last_error(e.what());
        return e.status();
    } catch (const std::bad_alloc &) {
        set_last_error("out of memory");
        return VOCARET_ERR_OUT_OF_MEMORY;
    } catch (const std::exception &e) {
        set_last_error(std::string("internal error: ") + e.what());
        return VOCARET_ERR_INTERNAL;
    } catch (...) {
        set_last_error("internal error (unknown exception)");
        return VOCARET_ERR_INTERNAL;
    }
}

std::atomic<uint64_t> g_context_ids{1};

// ABI v1 is the first released layout. Public structs have no implicit
// padding (explicit reserved_ fields), so sizeof is the end of the last field;
// fields are only ever appended, and every release that appends fields adds
// its size to released_size_ok (common.h) and a line here.
#define VOCARET_ASSERT_LAYOUT(T, last, size)                                                    \
    static_assert(sizeof(T) == (size), #T ": size changed (append-only: add a released size)"); \
    static_assert(offsetof(T, last) + sizeof(((T *)nullptr)->last) == sizeof(T), #T ": implicit trailing padding")
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFull
VOCARET_ASSERT_LAYOUT(vocaret_engine_config, reserved_, 64);
VOCARET_ASSERT_LAYOUT(vocaret_engine_stats, decode_ms_total, 64);
VOCARET_ASSERT_LAYOUT(vocaret_model_config, path, 24);
VOCARET_ASSERT_LAYOUT(vocaret_model_info, reserved_, 160);
VOCARET_ASSERT_LAYOUT(vocaret_context, reserved_, 32);
VOCARET_ASSERT_LAYOUT(vocaret_session_config, endpoint_open_silence_ms, 144);
VOCARET_ASSERT_LAYOUT(vocaret_word, flags, 24);
VOCARET_ASSERT_LAYOUT(vocaret_event, word_originals, 160); // pass 8 appended command..word_originals (was 120)
VOCARET_ASSERT_LAYOUT(vocaret_level, audio_ms, 64);
#endif

template <typename T>
void check_size(uint32_t struct_size, const char *name, bool out_struct = false) {
    if (!released_size_ok<T>(struct_size))
        fail(VOCARET_ERR_INVALID_ARGUMENT, std::string(name) + ".struct_size " + std::to_string(struct_size) +
                                                " is not a released size of this struct (ABI v1: " +
                                                std::to_string(sizeof(T)) + "); " + (out_struct ? std::string("set struct_size = sizeof") : std::string("initialise it with ") + name + "_init"));
}

// Default message for a status returned without its own detail.
const char *status_detail(vocaret_status st) {
    switch (st) {
    case VOCARET_ERR_SHUTDOWN: return "the engine has been destroyed";
    case VOCARET_ERR_CANCELLED: return "the session was woken (vocaret_session_wake) or closed";
    case VOCARET_ERR_MODEL_NOT_LOADED: return "no model is loaded under this id";
    case VOCARET_ERR_MODEL_IN_USE: return "the model is used by an open session";
    case VOCARET_ERR_OUT_OF_MEMORY: return "out of memory";
    case VOCARET_ERR_INVALID_STATE: return "the session is not in a state that allows this call";
    default: return vocaret_status_string(st);
    }
}
vocaret_status report_status(vocaret_status st) { return report(st, status_detail(st)); }

constexpr uint32_t kDefaultCommitPauseMs = 300;
constexpr uint32_t kDefaultCommitMinSpeechMs = 2000;
constexpr uint32_t kDefaultEndpointOpenMs = 1000; // endpoint while the text is mid-sentence (pass 6)

constexpr size_t kMaxVocabulary = 1000;
constexpr size_t kMaxTermBytes = 256;
constexpr size_t kPrecedingTailBytes = 2048;
constexpr float kDefaultBoost = 2.0f;

std::shared_ptr<const ContextSnapshot> parse_context(const vocaret_context *in, bool allow_zero_size) {
    auto snap = std::make_shared<ContextSnapshot>();
    snap->id = g_context_ids.fetch_add(1);
    snap->boost = kDefaultBoost;
    if (!in) return snap;
    if (in->struct_size == 0 && allow_zero_size) return snap; // nested, never initialised: empty
    vocaret_context c;
    vocaret_context_init(&c);
    check_size<vocaret_context>(in->struct_size, "vocaret_context");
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
        if (!c.vocabulary) fail(VOCARET_ERR_INVALID_ARGUMENT, "context.vocabulary is NULL but vocabulary_count > 0");
        if (c.vocabulary_count > kMaxVocabulary)
            fail(VOCARET_ERR_INVALID_CONFIG, "context.vocabulary_count exceeds " + std::to_string(kMaxVocabulary));
        for (uint32_t i = 0; i < c.vocabulary_count; ++i) {
            if (!c.vocabulary[i]) fail(VOCARET_ERR_INVALID_ARGUMENT, "context.vocabulary[" + std::to_string(i) + "] is NULL");
            std::string term = trim_ws(copy_utf8_arg(c.vocabulary[i], "context.vocabulary term"));
            if (term.empty()) continue;
            if (term.size() > kMaxTermBytes)
                fail(VOCARET_ERR_INVALID_CONFIG, "context.vocabulary term longer than " + std::to_string(kMaxTermBytes) + " bytes");
            snap->vocab.push_back(std::move(term));
        }
    }
    if (!std::isfinite(c.vocabulary_boost) || c.vocabulary_boost > 20.0f)
        fail(VOCARET_ERR_INVALID_CONFIG, "context.vocabulary_boost must be finite and <= 20");
    if (c.vocabulary_boost > 0) snap->boost = c.vocabulary_boost;
    else if (c.vocabulary_boost < 0) snap->boost = 0; // prompt-only biasing
    return snap;
}

void parse_session_config(const vocaret_session_config &c, SessionConfig &out) {
    auto range = [](const char *name, uint64_t v, uint64_t lo, uint64_t hi) {
        if (v < lo || v > hi)
            fail(VOCARET_ERR_INVALID_CONFIG, std::string(name) + " = " + std::to_string(v) + " is out of range [" +
                                                  std::to_string(lo) + ", " + std::to_string(hi) + "]");
    };
    out.input_rate = c.input_sample_rate ? c.input_sample_rate : 16000;
    range("input_sample_rate", out.input_rate, 8000, 192000);
    if (!c.model_id) fail(VOCARET_ERR_INVALID_ARGUMENT, "model_id is NULL");
    out.model_id = copy_utf8_arg(c.model_id, "model_id");
    out.languages = parse_language_list(c.languages);
    if (c.initial_language && c.initial_language[0]) {
        std::string il = trim_ws(copy_utf8_arg(c.initial_language, "initial_language"));
        for (auto &ch : il) ch = static_cast<char>((ch >= 'A' && ch <= 'Z') ? ch + 32 : ch);
        bool found = false;
        for (const auto &l : out.languages) found = found || l == il;
        if (!found) fail(VOCARET_ERR_INVALID_CONFIG, "initial_language '" + il + "' is not in languages");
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
    range("vad_mode", static_cast<uint32_t>(c.vad_mode), VOCARET_VAD_AUTO, VOCARET_VAD_OFF);
    out.vad_mode = c.vad_mode;
    if (!std::isfinite(c.vad_threshold) || c.vad_threshold < 0.0f || c.vad_threshold >= 1.0f)
        fail(VOCARET_ERR_INVALID_CONFIG, "vad_threshold must be in [0, 1) (0 = default)");
    out.vad_threshold = c.vad_threshold > 0 ? c.vad_threshold : 0.5f;
    range("quality", static_cast<uint32_t>(c.quality), VOCARET_QUALITY_FAST, VOCARET_QUALITY_ACCURATE);
    out.quality = c.quality;
    out.word_details = c.word_details != 0;
    out.suppress_hallucinations = c.suppress_hallucinations != 0;
    out.max_buffered_audio_ms = c.max_buffered_audio_ms ? c.max_buffered_audio_ms : 30000;
    range("max_buffered_audio_ms", out.max_buffered_audio_ms, 100, 600000);
    range("overrun_policy", static_cast<uint32_t>(c.overrun_policy), VOCARET_OVERRUN_REJECT,
          VOCARET_OVERRUN_DROP_OLDEST);
    out.overrun_policy = c.overrun_policy;
    out.max_queued_events = c.max_queued_events ? c.max_queued_events : 64;
    range("max_queued_events", out.max_queued_events, 8, 65536);
    // Appended fields (defaults when the caller's struct predates them).
    if (c.partial_model_id && c.partial_model_id[0]) out.partial_model_id = copy_utf8_arg(c.partial_model_id, "partial_model_id");
    else out.partial_model_id = out.model_id;
    // Pause commits are opt-in: 0 and VOCARET_COMMIT_OFF both mean off (the
    // max_utterance_ms cut still commits). Measured: on full FLEURS sets they
    // cost 2-3 WER points with turbo/medium (README "Measurements").
    if (c.commit_pause_ms == 0 || c.commit_pause_ms == VOCARET_COMMIT_OFF) {
        out.commits = false;
        out.commit_pause_ms = kDefaultCommitPauseMs;
    } else {
        range("commit_pause_ms", c.commit_pause_ms, 100, out.endpoint_silence_ms - 1);
        out.commits = true;
        out.commit_pause_ms = c.commit_pause_ms;
    }
    out.commit_min_speech_ms = c.commit_min_speech_ms ? c.commit_min_speech_ms : kDefaultCommitMinSpeechMs;
    range("commit_min_speech_ms", out.commit_min_speech_ms, 500, 20000);
    if (c.endpoint_open_silence_ms == VOCARET_ENDPOINT_OPEN_OFF) {
        out.endpoint_open_ms = out.endpoint_silence_ms;
    } else {
        out.endpoint_open_ms = c.endpoint_open_silence_ms ? c.endpoint_open_silence_ms
                                                          : std::max<uint32_t>(kDefaultEndpointOpenMs, out.endpoint_silence_ms);
        range("endpoint_open_silence_ms", out.endpoint_open_ms, out.endpoint_silence_ms, 10000);
    }
    if (c.cleanup == 0) {
        out.cleanup = VOCARET_CLEANUP_DEFAULT;
    } else if (c.cleanup == VOCARET_CLEANUP_OFF) {
        out.cleanup = 0;
    } else {
        const uint32_t known = VOCARET_CLEANUP_FILLERS | VOCARET_CLEANUP_REPEATS | VOCARET_CLEANUP_HYGIENE |
                               VOCARET_CLEANUP_SELF_CORRECTION | VOCARET_CLEANUP_SPOKEN_PUNCTUATION |
                               VOCARET_CLEANUP_NUMBERS | VOCARET_CLEANUP_SPOKEN_SYMBOLS | VOCARET_CLEANUP_COMMANDS;
        if (c.cleanup & ~known) fail(VOCARET_ERR_INVALID_CONFIG, "cleanup has unknown bits");
        out.cleanup = c.cleanup;
    }
}

const char *build_info_string() {
    static std::string info;
    static std::once_flag once;
    std::call_once(once, [] {
        std::string s = "vocaret " VOCARET_VERSION_STRING "; abi " + std::to_string(VOCARET_ABI_VERSION) + "; ";
#if VOCARET_HAVE_WHISPER
        s += "backend whisper.cpp 1.9.6 (" + std::string(VOCARET_WHISPER_COMMIT_STR).substr(0, 8) + "); ";
#if VOCARET_HAVE_PARAKEET
        s += "backend parakeet-tdt (whisper.cpp 1.9.6 parakeet, vendored); ";
#endif
#else
        s += "backend fake-only (VOCARET_WHISPER=OFF); ";
#endif
        s += "x86 baseline " VOCARET_X86_BASELINE_NAME "; gpu " VOCARET_GPU_NAME "; ";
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

VOCARET_API const char *vocaret_status_string(vocaret_status status) {
    switch (status) {
    case VOCARET_OK: return "ok";
    case VOCARET_ERR_INVALID_ARGUMENT: return "invalid argument";
    case VOCARET_ERR_INVALID_CONFIG: return "invalid config";
    case VOCARET_ERR_INVALID_STATE: return "invalid state";
    case VOCARET_ERR_UNSUPPORTED: return "unsupported";
    case VOCARET_ERR_MODEL_NOT_FOUND: return "model not found";
    case VOCARET_ERR_MODEL_INVALID: return "model invalid";
    case VOCARET_ERR_MODEL_NOT_LOADED: return "model not loaded";
    case VOCARET_ERR_MODEL_EXISTS: return "model exists";
    case VOCARET_ERR_MODEL_IN_USE: return "model in use";
    case VOCARET_ERR_OUT_OF_MEMORY: return "out of memory";
    case VOCARET_ERR_BUDGET_EXCEEDED: return "memory budget exceeded";
    case VOCARET_ERR_TOO_MANY_SESSIONS: return "too many sessions";
    case VOCARET_ERR_OVERRUN: return "overrun";
    case VOCARET_ERR_CANCELLED: return "cancelled";
    case VOCARET_ERR_SHUTDOWN: return "shutdown";
    case VOCARET_ERR_BACKEND: return "backend error";
    case VOCARET_ERR_INTERNAL: return "internal error";
    default: return "unknown status";
    }
}

VOCARET_API const char *vocaret_last_error_message(void) { return last_error(); }
VOCARET_API uint32_t vocaret_abi_version(void) { return VOCARET_ABI_VERSION; }
VOCARET_API const char *vocaret_version_string(void) { return VOCARET_VERSION_STRING; }

VOCARET_API const char *vocaret_build_info(void) {
    try {
        return build_info_string();
    } catch (...) {
        return "vocaret " VOCARET_VERSION_STRING;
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
vocaret_engine_config engine_config_defaults() {
    vocaret_engine_config c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    c.gpu = VOCARET_GPU_AUTO;
    c.log_level = VOCARET_LOG_WARN;
    return c;
}
vocaret_model_config model_config_defaults() {
    vocaret_model_config c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    return c;
}
vocaret_context context_defaults() {
    vocaret_context c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    return c;
}
vocaret_session_config session_config_defaults() {
    vocaret_session_config c;
    std::memset(&c, 0, sizeof(c));
    c.struct_size = sizeof(c);
    c.partials = 1;
    c.quality = VOCARET_QUALITY_BALANCED;
    c.suppress_hallucinations = 1;
    c.context = context_defaults();
    return c;
}
} // namespace

extern "C" {

VOCARET_API void vocaret_engine_config_init_sized(vocaret_engine_config *config, size_t struct_size) {
    init_sized(config, struct_size, engine_config_defaults());
}

VOCARET_API vocaret_status vocaret_engine_create(const vocaret_engine_config *config, vocaret_engine **out_engine) {
    return guarded([&]() -> vocaret_status {
        if (!out_engine) return report(VOCARET_ERR_INVALID_ARGUMENT, "out_engine is NULL");
        *out_engine = nullptr;
        if (!config) return report(VOCARET_ERR_INVALID_ARGUMENT, "config is NULL");
        vocaret_engine_config c = engine_config_defaults();
        check_size<vocaret_engine_config>(config->struct_size, "vocaret_engine_config");
        copy_versioned(config, c);
        EngineConfig ec;
        if (c.num_threads > 64) return report(VOCARET_ERR_INVALID_CONFIG, "num_threads must be <= 64");
        // All physical cores, at most 8; on a hybrid CPU the performance cores
        // when there are enough of them (see default_compute_threads). This is
        // safe since the ggml barrier patch (native/patches/ggml): before it,
        // an oversubscribed machine made a decode stall for over a minute; with
        // it two processes at 8 threads each on 8 cores take about 3x as long
        // as one alone.
        ec.num_threads = c.num_threads
                             ? c.num_threads
                             : static_cast<uint32_t>(default_compute_threads(physical_cores(), performance_cores(), 8));
        if (c.max_parallel_decodes > 8) return report(VOCARET_ERR_INVALID_CONFIG, "max_parallel_decodes must be <= 8");
        ec.max_parallel_decodes = c.max_parallel_decodes ? c.max_parallel_decodes : 1;
        if (c.max_sessions > 4096) return report(VOCARET_ERR_INVALID_CONFIG, "max_sessions must be <= 4096");
        ec.max_sessions = c.max_sessions ? c.max_sessions : 16;
        ec.memory_budget_bytes = c.memory_budget_bytes;
        if (c.gpu != VOCARET_GPU_OFF && c.gpu != VOCARET_GPU_AUTO)
            return report(VOCARET_ERR_INVALID_CONFIG, "gpu must be VOCARET_GPU_OFF or VOCARET_GPU_AUTO");
        ec.gpu = c.gpu;
        if (c.gpu_device < 0) return report(VOCARET_ERR_INVALID_CONFIG, "gpu_device must be >= 0");
        ec.gpu_device = c.gpu_device;
        if (c.log_level < VOCARET_LOG_OFF || c.log_level > VOCARET_LOG_DEBUG)
            return report(VOCARET_ERR_INVALID_CONFIG, "log_level must be VOCARET_LOG_OFF..VOCARET_LOG_DEBUG");
        if (c.vad_model_path && c.vad_model_path[0])
            ec.vad_model_path = copy_utf8_arg(c.vad_model_path, "vad_model_path");
        auto e = std::make_shared<Engine>(ec, c.log_fn, c.log_user, c.log_fn ? c.log_level : VOCARET_LOG_OFF);
        e->start();
        auto *h = new vocaret_engine{e};
        live_counters().handles++;
        *out_engine = h;
        return VOCARET_OK;
    });
}

VOCARET_API void vocaret_engine_destroy(vocaret_engine *engine) {
    if (!engine) return;
    try {
        engine->impl->destroy();
    } catch (...) {
    }
    delete engine;
    live_counters().handles--;
}

VOCARET_API vocaret_status vocaret_engine_get_stats(vocaret_engine *engine, vocaret_engine_stats *out_stats) {
    return guarded([&]() -> vocaret_status {
        if (!engine || !out_stats) return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
        check_size<vocaret_engine_stats>(out_stats->struct_size, "vocaret_engine_stats", true);
        vocaret_engine_stats st;
        std::memset(&st, 0, sizeof(st));
        vocaret_status rc = engine->impl->stats(st);
        write_versioned(out_stats, st);
        return report_status(rc);
    });
}

// ---------------------------------------------------------------- models ---

VOCARET_API void vocaret_model_config_init_sized(vocaret_model_config *config, size_t struct_size) {
    init_sized(config, struct_size, model_config_defaults());
}


namespace {
void parse_model_config(const vocaret_model_config *config, std::string &id, std::string &path, uint32_t &flags) {
    if (!config) fail(VOCARET_ERR_INVALID_ARGUMENT, "config is NULL");
    vocaret_model_config c = model_config_defaults();
    check_size<vocaret_model_config>(config->struct_size, "vocaret_model_config");
    copy_versioned(config, c);
    if (!c.id) fail(VOCARET_ERR_INVALID_ARGUMENT, "model id is NULL");
    if (!c.path) fail(VOCARET_ERR_INVALID_ARGUMENT, "model path is NULL");
    id = copy_utf8_arg(c.id, "model id");
    if (id.empty() || id.size() > 63) fail(VOCARET_ERR_INVALID_ARGUMENT, "model id must be 1..63 bytes");
    path = copy_utf8_arg(c.path, "model path");
    if (path.empty()) fail(VOCARET_ERR_MODEL_NOT_FOUND, "model path is empty");
    if (c.flags & ~VOCARET_MODEL_FLAG_WARMUP) fail(VOCARET_ERR_INVALID_CONFIG, "unknown model flags");
    flags = c.flags;
}
} // namespace

VOCARET_API vocaret_status vocaret_engine_load_model(vocaret_engine *engine, const vocaret_model_config *config) {
    return guarded([&]() -> vocaret_status {
        if (!engine) return report(VOCARET_ERR_INVALID_ARGUMENT, "engine is NULL");
        std::string id, path;
        uint32_t flags = 0;
        parse_model_config(config, id, path, flags);
        if (engine->impl->is_shutdown()) return report(VOCARET_ERR_SHUTDOWN, "the engine has been destroyed");
        return engine->impl->load_model(id, path, flags);
    });
}

VOCARET_API vocaret_status vocaret_engine_load_model_async(vocaret_engine *engine,
                                                              const vocaret_model_config *config,
                                                              vocaret_load_fn done, void *user) {
    return guarded([&]() -> vocaret_status {
        if (!engine) return report(VOCARET_ERR_INVALID_ARGUMENT, "engine is NULL");
        std::string id, path;
        uint32_t flags = 0;
        parse_model_config(config, id, path, flags);
        if (engine->impl->is_shutdown()) return report(VOCARET_ERR_SHUTDOWN, "the engine has been destroyed");
        return engine->impl->load_model_async(id, path, flags, done, user);
    });
}

VOCARET_API vocaret_status vocaret_engine_unload_model(vocaret_engine *engine, const char *id) {
    return guarded([&]() -> vocaret_status {
        if (!engine || !id) return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
        std::string sid = copy_utf8_arg(id, "model id");
        return report_status(engine->impl->unload_model(sid));
    });
}

VOCARET_API vocaret_status vocaret_engine_get_model_info(vocaret_engine *engine, const char *id,
                                                            vocaret_model_info *out_info) {
    return guarded([&]() -> vocaret_status {
        if (!engine || !id || !out_info) return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
        check_size<vocaret_model_info>(out_info->struct_size, "vocaret_model_info", true);
        std::string sid = copy_utf8_arg(id, "model id");
        vocaret_model_info info;
        std::memset(&info, 0, sizeof(info));
        vocaret_status rc = engine->impl->model_info(sid, info);
        if (rc == VOCARET_ERR_MODEL_NOT_LOADED) return report(rc, ("no model is loaded under id '" + sid + "'").c_str());
        if (rc != VOCARET_OK) return report_status(rc);
        write_versioned(out_info, info);
        return VOCARET_OK;
    });
}

// -------------------------------------------------------------- sessions ---

VOCARET_API void vocaret_context_init_sized(vocaret_context *context, size_t struct_size) {
    init_sized(context, struct_size, context_defaults());
}

VOCARET_API void vocaret_session_config_init_sized(vocaret_session_config *config, size_t struct_size) {
    init_sized(config, struct_size, session_config_defaults());
}

VOCARET_API vocaret_status vocaret_session_open(vocaret_engine *engine, const vocaret_session_config *config,
                                                   vocaret_session **out_session) {
    return guarded([&]() -> vocaret_status {
        if (!out_session) return report(VOCARET_ERR_INVALID_ARGUMENT, "out_session is NULL");
        *out_session = nullptr;
        if (!engine || !config) return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
        vocaret_session_config c = session_config_defaults();
        check_size<vocaret_session_config>(config->struct_size, "vocaret_session_config");
        copy_versioned(config, c);
        SessionConfig sc;
        parse_session_config(c, sc);
        auto ctx = parse_context(&c.context, true);
        std::shared_ptr<Session> s;
        vocaret_status rc = engine->impl->open_session(std::move(sc), std::move(ctx), s);
        if (rc != VOCARET_OK) return report_status(rc);
        auto *h = new vocaret_session{s};
        live_counters().handles++;
        *out_session = h;
        return VOCARET_OK;
    });
}

VOCARET_API void vocaret_session_close(vocaret_session *session) {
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

VOCARET_API vocaret_status vocaret_session_wake(vocaret_session *session) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        std::shared_ptr<Session>(session->impl)->wake();
        return VOCARET_OK;
    });
}

VOCARET_API vocaret_status vocaret_session_push_audio(vocaret_session *session, const float *samples,
                                                         size_t sample_count) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        if (!samples && sample_count > 0) return report(VOCARET_ERR_INVALID_ARGUMENT, "samples is NULL");
        vocaret_status rc = std::shared_ptr<Session>(session->impl)->push(samples, sample_count, nullptr);
        if (rc == VOCARET_ERR_OVERRUN) return report(rc, "input buffer full (max_buffered_audio_ms); nothing was taken");
        if (rc == VOCARET_ERR_INVALID_STATE) return report(rc, "session does not accept audio (finished or cancelled; call reset)");
        return report_status(rc);
    });
}

VOCARET_API vocaret_status vocaret_session_push_audio_i16(vocaret_session *session, const int16_t *samples,
                                                             size_t sample_count) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        if (!samples && sample_count > 0) return report(VOCARET_ERR_INVALID_ARGUMENT, "samples is NULL");
        vocaret_status rc = std::shared_ptr<Session>(session->impl)->push(nullptr, sample_count, samples);
        if (rc == VOCARET_ERR_OVERRUN) return report(rc, "input buffer full (max_buffered_audio_ms); nothing was taken");
        if (rc == VOCARET_ERR_INVALID_STATE) return report(rc, "session does not accept audio (finished or cancelled; call reset)");
        return report_status(rc);
    });
}

VOCARET_API vocaret_status vocaret_session_finish(vocaret_session *session) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        vocaret_status rc = std::shared_ptr<Session>(session->impl)->finish();
        if (rc == VOCARET_ERR_INVALID_STATE) return report(rc, "finish() already called, or session cancelled");
        return report_status(rc);
    });
}

VOCARET_API vocaret_status vocaret_session_flush(vocaret_session *session) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        vocaret_status rc = std::shared_ptr<Session>(session->impl)->flush();
        if (rc == VOCARET_ERR_INVALID_STATE) return report(rc, "session does not accept audio (finished or cancelled; call reset)");
        if (rc == VOCARET_ERR_OVERRUN) return report(rc, "too many flushes are pending; poll their FLUSHED events first");
        return report_status(rc);
    });
}

VOCARET_API vocaret_status vocaret_session_reset(vocaret_session *session) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->reset());
    });
}

VOCARET_API vocaret_status vocaret_session_cancel(vocaret_session *session) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->cancel());
    });
}

VOCARET_API vocaret_status vocaret_session_set_context(vocaret_session *session, const vocaret_context *context) {
    return guarded([&]() -> vocaret_status {
        if (!session || !context) return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
        auto ctx = parse_context(context, false);
        return report_status(std::shared_ptr<Session>(session->impl)->set_context(std::move(ctx)));
    });
}

VOCARET_API vocaret_status vocaret_session_poll(vocaret_session *session, uint32_t timeout_ms,
                                                   vocaret_event **out_event) {
    return guarded([&]() -> vocaret_status {
        if (!out_event) return report(VOCARET_ERR_INVALID_ARGUMENT, "out_event is NULL");
        *out_event = nullptr;
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->poll(timeout_ms, out_event));
    });
}

VOCARET_API void vocaret_event_free(vocaret_event *event) { free_event(event); }

VOCARET_API vocaret_status vocaret_session_set_notify(vocaret_session *session, vocaret_notify_fn fn, void *user) {
    return guarded([&]() -> vocaret_status {
        if (!session) return report(VOCARET_ERR_INVALID_ARGUMENT, "session is NULL");
        return report_status(std::shared_ptr<Session>(session->impl)->set_notify(fn, user));
    });
}

VOCARET_API vocaret_status vocaret_session_get_level(vocaret_session *session, vocaret_level *out_level) {
    if (!session || !out_level) return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
    if (!released_size_ok<vocaret_level>(out_level->struct_size))
        return report(VOCARET_ERR_INVALID_ARGUMENT,
                      "vocaret_level.struct_size is not a released size of this struct; set it to sizeof(vocaret_level)");
    // Wait-free path: no allocation, no locks, cannot throw.
    vocaret_status rc = std::shared_ptr<Session>(session->impl)->get_level(out_level);
    if (rc != VOCARET_OK) set_last_error(status_detail(rc));
    return rc;
}

// ----------------------------------------------------------- diagnostics ---

vocaret_status vocaret_debug_detect_language(vocaret_engine *engine, const char *model_id, const float *pcm16k,
                                               size_t n_samples, const char *languages, int audio_ctx,
                                               char *out_lang, float *out_p, double *out_ms) {
    return guarded([&]() -> vocaret_status {
        if (!engine || !model_id || !pcm16k || !out_lang || !out_p || !out_ms)
            return report(VOCARET_ERR_INVALID_ARGUMENT, "NULL argument");
        auto be = engine->impl->find_backend(model_id);
        if (!be) return report(VOCARET_ERR_MODEL_NOT_LOADED, "no such model");
        DetectParams dp;
        dp.samples = pcm16k;
        dp.n_samples = n_samples;
        dp.candidates = parse_language_list(languages);
        dp.audio_ctx = audio_ctx;
        dp.n_threads = static_cast<int>(engine->impl->compute_threads());
        DetectOutput out;
        be->detect_language(dp, out);
        if (out.failed || out.probs.empty()) return report(VOCARET_ERR_BACKEND, "language detection failed");
        auto best = out.probs.front();
        for (const auto &p : out.probs)
            if (p.second > best.second) best = p;
        std::snprintf(out_lang, 8, "%s", best.first.c_str());
        *out_p = best.second;
        *out_ms = out.ms;
        return VOCARET_OK;
    });
}

} // extern "C"
