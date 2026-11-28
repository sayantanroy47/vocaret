// Minimal test helpers (no framework).
#pragma once

#include "debug.h"
#include "vocaret.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <execinfo.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace t {

#if defined(__linux__)
// Debug aid for hangs (no gdb on the CI box): SIGQUIT to the process makes
// every thread print its backtrace to stderr.
inline void dump_this_thread(int) {
    void *buf[64];
    int n = backtrace(buf, 64);
    char hdr[64];
    int len = std::snprintf(hdr, sizeof(hdr), "--- thread %ld\n", static_cast<long>(syscall(SYS_gettid)));
    if (write(2, hdr, size_t(len)) < 0) return;
    backtrace_symbols_fd(buf, n, 2);
}
inline void on_quit(int sig) {
    const long self = static_cast<long>(syscall(SYS_gettid));
    if (DIR *d = opendir("/proc/self/task")) {
        while (dirent *e = readdir(d)) {
            const long tid = std::atol(e->d_name);
            if (tid > 0 && tid != self) syscall(SYS_tgkill, getpid(), tid, SIGUSR2);
        }
        closedir(d);
    }
    dump_this_thread(sig);
}
inline bool install_stack_dumper() {
    signal(SIGQUIT, on_quit);
    signal(SIGUSR2, dump_this_thread);
    return true;
}
inline const bool g_stack_dumper = install_stack_dumper();
#endif

inline int &failures() {
    static int f = 0;
    return f;
}

#define CHECK(cond)                                                                                    \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);              \
            ++t::failures();                                                                           \
        }                                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                                            \
    do {                                                                                                          \
        auto va_ = (a);                                                                                           \
        auto vb_ = (b);                                                                                           \
        if (!(va_ == vb_)) {                                                                                      \
            std::fprintf(stderr, "%s:%d: CHECK_EQ failed: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, \
                         (long long)va_, (long long)vb_);                                                         \
            ++t::failures();                                                                                      \
        }                                                                                                         \
    } while (0)

#define CHECK_ST(expr, expected)                                                                                  \
    do {                                                                                                          \
        vocaret_status st_ = (expr);                                                                              \
        if (st_ != (expected)) {                                                                                  \
            std::fprintf(stderr, "%s:%d: %s returned %s (%d), expected %s; last error: %s\n", __FILE__, __LINE__, \
                         #expr, vocaret_status_string(st_), (int)st_, vocaret_status_string(expected),            \
                         vocaret_last_error_message());                                                           \
            ++t::failures();                                                                                      \
        }                                                                                                         \
    } while (0)

#define REQUIRE(cond)                                                                                  \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr, "%s:%d: REQUIRE failed: %s\n", __FILE__, __LINE__, #cond);            \
            std::exit(1);                                                                              \
        }                                                                                              \
    } while (0)

inline double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

inline int finish(const char *name) {
    if (failures()) {
        std::fprintf(stderr, "%s: %d failure(s)\n", name, failures());
        return 1;
    }
    std::printf("%s: OK\n", name);
    return 0;
}

// Audio generators.
inline std::vector<float> tone(double seconds, double hz = 220.0, float amp = 0.3f, int rate = 16000) {
    std::vector<float> v(size_t(seconds * rate));
    for (size_t i = 0; i < v.size(); ++i) v[i] = amp * float(std::sin(2 * 3.14159265358979 * hz * double(i) / rate));
    return v;
}
inline std::vector<float> silence(double seconds, int rate = 16000) { return std::vector<float>(size_t(seconds * rate), 0.0f); }
inline std::vector<float> noise(double seconds, float amp = 0.3f, int rate = 16000, uint32_t seed = 1) {
    std::vector<float> v(size_t(seconds * rate));
    for (auto &x : v) {
        seed = seed * 1664525u + 1013904223u;
        x = amp * (float(seed >> 8) / float(1u << 24) * 2.0f - 1.0f);
    }
    return v;
}
// A crude "speech-like" signal: harmonic stack with syllabic amplitude modulation.
inline std::vector<float> speechlike(double seconds, int rate = 16000) {
    std::vector<float> v(size_t(seconds * rate));
    for (size_t i = 0; i < v.size(); ++i) {
        double t = double(i) / rate;
        double env = 0.5 + 0.5 * std::sin(2 * 3.14159265358979 * 4.0 * t);
        double s = 0;
        for (int h = 1; h <= 8; ++h) s += std::sin(2 * 3.14159265358979 * 140.0 * h * t) / h;
        v[i] = float(0.15 * env * s);
    }
    return v;
}
inline void append(std::vector<float> &a, const std::vector<float> &b) {
    // resize + copy rather than insert(): GCC 11 reports a false
    // -Wstringop-overflow for insert() into a vector it believes is empty.
    const size_t n = a.size();
    a.resize(n + b.size());
    std::copy(b.begin(), b.end(), a.begin() + static_cast<std::ptrdiff_t>(n));
}

struct Engine {
    vocaret_engine *e = nullptr;
    explicit Engine(unsigned workers = 1, unsigned threads = 2, unsigned max_sessions = 0) {
        vocaret_engine_config c;
        vocaret_engine_config_init(&c);
        c.max_parallel_decodes = workers;
        c.num_threads = threads;
        c.max_sessions = max_sessions;
        REQUIRE(vocaret_engine_create(&c, &e) == VOCARET_OK);
    }
    ~Engine() {
        if (e) vocaret_engine_destroy(e);
    }
    void load(const char *id, const char *path) {
        vocaret_model_config m;
        vocaret_model_config_init(&m);
        m.id = id;
        m.path = path;
        vocaret_status st = vocaret_engine_load_model(e, &m);
        if (st != VOCARET_OK) std::fprintf(stderr, "load %s: %s\n", path, vocaret_last_error_message());
        REQUIRE(st == VOCARET_OK);
    }
    void destroy() {
        vocaret_engine_destroy(e);
        e = nullptr;
    }
};

// A copy of `path` without its last `cut` bytes, next to the original (an
// interrupted download). Empty when it cannot be written; remove it after use.
inline std::string truncated_copy(const std::string &path, size_t cut) {
    const std::string out = path + ".truncated-test.tmp";
    std::FILE *in = std::fopen(path.c_str(), "rb");
    if (!in) return "";
    std::fseek(in, 0, SEEK_END);
    const long long size = static_cast<long long>(
#if defined(_WIN32)
        _ftelli64(in)
#else
        ftello(in)
#endif
    );
    std::fseek(in, 0, SEEK_SET);
    std::FILE *of = std::fopen(out.c_str(), "wb");
    if (!of || size <= static_cast<long long>(cut)) {
        std::fclose(in);
        if (of) std::fclose(of);
        return "";
    }
    std::vector<char> buf(size_t(1) << 20);
    long long left = size - static_cast<long long>(cut);
    bool ok = true;
    while (left > 0 && ok) {
        const size_t want = static_cast<size_t>(std::min<long long>(left, static_cast<long long>(buf.size())));
        const size_t got = std::fread(buf.data(), 1, want, in);
        ok = got == want && std::fwrite(buf.data(), 1, got, of) == got;
        left -= static_cast<long long>(got);
    }
    std::fclose(in);
    ok = std::fclose(of) == 0 && ok;
    if (!ok) {
        std::remove(out.c_str());
        return "";
    }
    return out;
}

// Loading a file cut `cut` bytes short must fail with MODEL_INVALID. A cut
// inside the last tensor is the case the backends' own loaders let through.
inline void check_truncated_model_refused(vocaret_engine *e, const std::string &model, size_t cut) {
    const std::string path = truncated_copy(model, cut);
    if (path.empty()) {
        std::printf("truncated-model check skipped (cannot write next to %s)\n", model.c_str());
        return;
    }
    vocaret_model_config m;
    vocaret_model_config_init(&m);
    m.id = "truncated";
    m.path = path.c_str();
    const vocaret_status st = vocaret_engine_load_model(e, &m);
    if (st != VOCARET_ERR_MODEL_INVALID) {
        std::fprintf(stderr,
                     "truncated model (%zu bytes short): load returned %s, expected MODEL_INVALID; last error: %s\n", cut,
                     vocaret_status_string(st), vocaret_last_error_message());
        ++failures();
        if (st == VOCARET_OK) vocaret_engine_unload_model(e, "truncated");
    }
    std::remove(path.c_str());
}

inline vocaret_session_config session_config(const char *model_id = "m") {
    vocaret_session_config c;
    vocaret_session_config_init(&c);
    c.model_id = model_id;
    // The longer mid-sentence endpoint depends on which decode has finished by
    // the time the silence is long enough, so utterance counts would depend on
    // machine speed (they did under TSan). Tests that count utterances use the
    // fixed endpoint; tests of the feature set the field themselves.
    c.endpoint_open_silence_ms = VOCARET_ENDPOINT_OPEN_OFF;
    return c;
}

inline vocaret_session *open(vocaret_engine *e, const vocaret_session_config &c) {
    vocaret_session *s = nullptr;
    vocaret_status st = vocaret_session_open(e, &c, &s);
    if (st != VOCARET_OK) std::fprintf(stderr, "open: %s: %s\n", vocaret_status_string(st), vocaret_last_error_message());
    REQUIRE(st == VOCARET_OK && s);
    return s;
}

// Pushes everything, waiting while the input buffer is full. A session that
// refuses pushes for a minute has stalled: that fails the test here instead of
// at the ctest timeout.
inline void push_all(vocaret_session *s, const std::vector<float> &a, size_t chunk = 1600) {
    for (size_t p = 0; p < a.size(); p += chunk) {
        size_t n = std::min(chunk, a.size() - p);
        const double t_end = now_ms() + 60000;
        while (true) {
            vocaret_status st = vocaret_session_push_audio(s, a.data() + p, n);
            if (st == VOCARET_OK) break;
            REQUIRE(st == VOCARET_ERR_OVERRUN);
            REQUIRE(now_ms() < t_end);
            sleep_ms(2);
        }
    }
}

struct Ev {
    int kind;
    uint64_t seq;
    uint32_t gen;
    uint32_t utt;
    std::string text;
    uint32_t stable;
    uint32_t dropped;
    int status;
    std::string language;
    uint32_t audio_start;
    uint32_t latency;
};

inline Ev take(vocaret_event *e) {
    Ev v{e->kind, e->sequence, e->generation, e->utterance_id, e->text, e->stable_bytes, e->dropped_ms, e->status,
         e->language, e->audio_start_ms, e->latency_ms};
    vocaret_event_free(e);
    return v;
}

// Polls until `until` returns true for an event, or timeout. Returns all events seen.
inline std::vector<Ev> poll_until(vocaret_session *s, const std::function<bool(const Ev &)> &until,
                                  double timeout_ms = 10000) {
    std::vector<Ev> out;
    const double t_end = now_ms() + timeout_ms;
    while (now_ms() < t_end) {
        vocaret_event *e = nullptr;
        vocaret_status st = vocaret_session_poll(s, 50, &e);
        if (st != VOCARET_OK) break;
        if (!e) continue;
        out.push_back(take(e));
        if (until(out.back())) break;
    }
    return out;
}

inline bool has_kind(const std::vector<Ev> &evs, int kind) {
    for (const auto &e : evs)
        if (e.kind == kind) return true;
    return false;
}

inline vocaret_debug_counts counts() {
    vocaret_debug_counts c;
    vocaret_debug_get_counts(&c);
    return c;
}

} // namespace t
