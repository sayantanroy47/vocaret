#include "log.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#if PARLANCE_HAVE_WHISPER
#include "whisper.h"
#endif
#if PARLANCE_HAVE_PARAKEET
#include "parakeet.h"
#endif

namespace parlance {

namespace {
thread_local LogSink *tl_sink = nullptr;
thread_local bool tl_quiet = false;
thread_local bool tl_demote_info = false;
thread_local MemCapture *tl_capture = nullptr;
#if PARLANCE_HAVE_WHISPER
thread_local int tl_last_level = PARLANCE_LOG_INFO;
#endif
} // namespace

LogSink::LogSink(parlance_log_fn fn, void *user, int level)
    : active_(fn != nullptr && level > 0), fn_(fn), user_(user), level_(level) {}

void LogSink::log(int level, const char *msg) {
    if (!enabled(level)) return;
    // Announce the call first, then re-check: disable() clears active_ and
    // then waits for inflight_ to drain, so no call can start after it
    // returns, and no lock is held while the host callback runs.
    inflight_.fetch_add(1, std::memory_order_seq_cst);
    if (active_.load(std::memory_order_seq_cst)) fn_(user_, static_cast<parlance_log_level>(level), msg);
    inflight_.fetch_sub(1, std::memory_order_seq_cst);
}

void LogSink::logf(int level, const char *fmt, ...) {
    if (!enabled(level)) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log(level, buf);
}

void LogSink::disable() {
    active_.store(false, std::memory_order_seq_cst);
    while (inflight_.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();
}

ScopedLogSink::ScopedLogSink(LogSink *sink) : prev_(tl_sink) { tl_sink = sink; }
ScopedLogSink::~ScopedLogSink() { tl_sink = prev_; }
LogSink *current_log_sink() { return tl_sink; }

ScopedQuietBackend::ScopedQuietBackend() : prev_(tl_quiet) { tl_quiet = true; }
ScopedQuietBackend::~ScopedQuietBackend() { tl_quiet = prev_; }
void set_backend_quiet(bool quiet) { tl_quiet = quiet; }

ScopedDemoteBackendInfo::ScopedDemoteBackendInfo() : prev_(tl_demote_info) { tl_demote_info = true; }
ScopedDemoteBackendInfo::~ScopedDemoteBackendInfo() { tl_demote_info = prev_; }

ScopedMemCapture::ScopedMemCapture(MemCapture *cap) : prev_(tl_capture) { tl_capture = cap; }
ScopedMemCapture::~ScopedMemCapture() { tl_capture = prev_; }

namespace {

#if PARLANCE_HAVE_WHISPER
double parse_mb(const char *text) {
    // "...  =   14.15 MB"
    const char *eq = std::strrchr(text, '=');
    if (!eq) return 0.0;
    return std::atof(eq + 1);
}

void capture_line(const char *text) {
    MemCapture *cap = tl_capture;
    if (!cap || !std::strstr(text, " MB")) return;
    if (std::strstr(text, "kv self size") || std::strstr(text, "kv cross size") || std::strstr(text, "kv pad  size")) {
        double mb = parse_mb(text);
        // kv self is re-allocated for beam search with (n_decoders + 2) times
        // the space; account the worst case (beam 5) up front.
        if (std::strstr(text, "kv self size")) mb *= 7.0;
        cap->kv_mb += mb;
        cap->lines++;
    } else if (std::strstr(text, "compute buffer (")) {
        cap->compute_mb += parse_mb(text);
        cap->lines++;
    } else if (std::strstr(text, "total size =")) {
        cap->model_mb += parse_mb(text);
        cap->lines++;
    } else if (const char *plus = std::strstr(text, "MB (meta) +")) {
        // parakeet: "enc_out state:    0.01 MB (meta) +   12.34 MB (data)"
        cap->kv_mb += std::atof(plus + std::strlen("MB (meta) +"));
        cap->lines++;
    }
}

void backend_log_trampoline(enum ggml_log_level level, const char *text, void * /*user*/) {
    if (!text) return;
    capture_line(text);
    LogSink *sink = tl_sink;
    if (!sink) return;
    int lvl;
    switch (level) {
    case GGML_LOG_LEVEL_DEBUG: lvl = PARLANCE_LOG_DEBUG; break;
    case GGML_LOG_LEVEL_INFO: lvl = PARLANCE_LOG_INFO; break;
    case GGML_LOG_LEVEL_WARN: lvl = PARLANCE_LOG_WARN; break;
    case GGML_LOG_LEVEL_ERROR: lvl = PARLANCE_LOG_ERROR; break;
    case GGML_LOG_LEVEL_CONT: lvl = tl_last_level; break;
    default: lvl = PARLANCE_LOG_DEBUG; break;
    }
    if (level != GGML_LOG_LEVEL_CONT) tl_last_level = lvl;
    if (tl_quiet && (lvl == PARLANCE_LOG_ERROR || lvl == PARLANCE_LOG_WARN)) lvl = PARLANCE_LOG_DEBUG;
    if (tl_demote_info && lvl == PARLANCE_LOG_INFO) lvl = PARLANCE_LOG_DEBUG;
    if (!sink->enabled(lvl)) return;
    char buf[1024];
    std::snprintf(buf, sizeof(buf), "%s", text);
    size_t n = std::strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
    if (n == 0 || (n == 1 && buf[0] == '.')) return; // progress dots
    sink->log(lvl, buf);
}
#endif

std::once_flag g_hook_once;

} // namespace

void install_backend_log_hook() {
    std::call_once(g_hook_once, [] {
#if PARLANCE_HAVE_WHISPER
        whisper_log_set(backend_log_trampoline, nullptr);
#endif
#if PARLANCE_HAVE_PARAKEET
        parakeet_log_set(backend_log_trampoline, nullptr);
#endif
    });
}

} // namespace parlance
