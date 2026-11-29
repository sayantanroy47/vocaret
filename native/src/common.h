// Internal utilities shared by every layer. Nothing here is part of the ABI.
#pragma once

#include "vocaret.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace vocaret {

constexpr int kSampleRate = 16000;           // whisper's rate; the internal clock
constexpr int kSamplesPerMs = kSampleRate / 1000;

using Clock = std::chrono::steady_clock;

inline double now_ms() {
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}

// Thrown inside the library, converted to a status at the ABI boundary.
class Error : public std::exception {
public:
    Error(vocaret_status s, std::string m) : status_(s), msg_(std::move(m)) {}
    const char *what() const noexcept override { return msg_.c_str(); }
    vocaret_status status() const { return status_; }

private:
    vocaret_status status_;
    std::string msg_;
};

[[noreturn]] void fail(vocaret_status status, const std::string &message);

// Thread-local "last error" used by vocaret_last_error_message.
// Neither overload throws: an error path must never raise across the C API.
void set_last_error(const std::string &message) noexcept;
void set_last_error(const char *message) noexcept; // NULL = empty
const char *last_error();

// ---------------------------------------------------------------- UTF-8 ----

bool utf8_valid(const char *s, size_t n);
inline bool utf8_valid(const std::string &s) { return utf8_valid(s.data(), s.size()); }
// Replaces invalid sequences with U+FFFD.
std::string utf8_sanitize(const std::string &s);
// Largest p <= pos that starts a code point.
size_t utf8_floor(const std::string &s, size_t pos);
// Decodes one code point at s[i]; returns its byte length (>=1). Invalid -> U+FFFD, len 1.
size_t utf8_decode(const std::string &s, size_t i, uint32_t *cp);
void utf8_append(std::string &out, uint32_t cp);

std::string trim_ws(const std::string &s);

// Copies a C string argument, validating UTF-8 (INVALID_ARGUMENT otherwise).
std::string copy_utf8_arg(const char *s, const char *what);

// Copies at most sizeof(T) bytes of a caller struct whose first member is
// struct_size, into a value pre-initialised with defaults.
template <typename T>
bool copy_versioned(const T *in, T &out) {
    // The caller has checked in->struct_size with released_size_ok: it is a
    // released size (today only sizeof(T)) or larger (a newer caller, whose
    // extra fields are ignored).
    if (!in) return false;
    std::memcpy(static_cast<void *>(&out), in, sizeof(T));
    out.struct_size = static_cast<uint32_t>(sizeof(T));
    return true;
}

// struct_size of a public struct is acceptable: equal to a released size of
// that struct, or larger than the newest one. ABI v1 has released exactly
// one size per struct, the current sizeof; every release that appends
// fields adds its size here (and to the static_asserts in c_api.cpp).
template <typename T>
bool released_size_ok(uint32_t struct_size) {
    return struct_size >= sizeof(T);
}

// Out-struct protocol: the caller sets struct_size (checked with
// released_size_ok); the library writes its own size and sets struct_size
// to the number of bytes written.
template <typename T>
bool write_versioned(T *out, const T &value) {
    if (!out || !released_size_ok<T>(out->struct_size)) return false;
    std::memcpy(static_cast<void *>(out), &value, sizeof(T));
    out->struct_size = static_cast<uint32_t>(sizeof(T));
    return true;
}

// ------------------------------------------------------------ live counts ----
// Debug counters of live internal objects (see src/debug.h).
struct LiveCounters {
    std::atomic<int64_t> engines{0};
    std::atomic<int64_t> sessions{0};
    std::atomic<int64_t> events{0};
    std::atomic<int64_t> jobs{0};
    std::atomic<int64_t> models{0};
    std::atomic<int64_t> handles{0};
    std::atomic<int64_t> commits{0};
    std::atomic<int64_t> parked_polls{0};
};
LiveCounters &live_counters();

// Fault injection for tests (src/debug.h): the next `n` passes through a site
// throw std::bad_alloc. Sites: 1 = publishing a decode result, 2 = building a
// decode job in a worker, 3 = an ingest round. Site 4 does not throw: the
// Silero VAD reports a failure, as it does when its model cannot be run.
enum FaultSite { kFaultPublish = 1, kFaultBuildJob = 2, kFaultIngest = 3, kFaultVad = 4, kFaultSites = 5 };
bool take_fault(int site);

} // namespace vocaret
