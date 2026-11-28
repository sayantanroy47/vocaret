// Log routing. Every message goes through the engine's LogSink; with no log_fn
// nothing is printed anywhere. whisper/ggml logging is process-global, so a
// single trampoline is installed once and dispatches to the sink bound to the
// calling thread (each library thread binds its engine's sink; lines from
// threads with no binding, e.g. ggml's transient compute threads, are dropped).
#pragma once

#include "vocaret.h"

#include <atomic>
#include <cstdarg>
#include <mutex>
#include <string>

namespace vocaret {

class LogSink {
public:
    LogSink(vocaret_log_fn fn, void *user, int level);
    bool enabled(int level) const {
        return active_.load(std::memory_order_relaxed) && level > 0 && level <= level_;
    }
    void log(int level, const char *msg);
    void logf(int level, const char *fmt, ...)
#if defined(__GNUC__)
        __attribute__((format(printf, 3, 4)))
#endif
        ;
    // After this returns the callback is never invoked again. Waits only for
    // invocations already running (no lock is held while the host runs).
    void disable();

private:
    std::atomic<bool> active_;
    std::atomic<int> inflight_{0};
    const vocaret_log_fn fn_;
    void *const user_;
    const int level_;
};

// Binds a sink to the current thread for routing backend (whisper/ggml) logs.
class ScopedLogSink {
public:
    explicit ScopedLogSink(LogSink *sink);
    ~ScopedLogSink();
    ScopedLogSink(const ScopedLogSink &) = delete;
    ScopedLogSink &operator=(const ScopedLogSink &) = delete;

private:
    LogSink *prev_;
};

LogSink *current_log_sink();

// While alive on a thread, backend ERROR lines are demoted to DEBUG (used
// while a decode is being aborted, where whisper reports "failed to encode").
class ScopedQuietBackend {
public:
    ScopedQuietBackend();
    ~ScopedQuietBackend();

private:
    bool prev_;
};
void set_backend_quiet(bool quiet);

// While alive on a thread, backend INFO lines are demoted to DEBUG (the
// streaming VAD logs three INFO lines per call).
class ScopedDemoteBackendInfo {
public:
    ScopedDemoteBackendInfo();
    ~ScopedDemoteBackendInfo();

private:
    bool prev_;
};

// Collects whisper's own "... size = X MB" / "compute buffer (...) = X MB"
// reports on this thread (exact state sizes for memory accounting).
struct MemCapture {
    double kv_mb = 0;
    double compute_mb = 0;
    double model_mb = 0;
    int lines = 0;
};
class ScopedMemCapture {
public:
    explicit ScopedMemCapture(MemCapture *cap);
    ~ScopedMemCapture();

private:
    MemCapture *prev_;
};

// Installs the whisper/ggml log trampoline exactly once per process. Must be
// called before the first whisper/ggml call.
void install_backend_log_hook();

#define PL_LOG(sink, lvl, ...)                                              \
    do {                                                                    \
        if ((sink) && (sink)->enabled(lvl)) (sink)->logf(lvl, __VA_ARGS__); \
    } while (0)

} // namespace vocaret
