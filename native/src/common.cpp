#include "common.h"
#include "debug.h"

namespace parlance {

namespace {
thread_local std::string tl_last_error;
} // namespace

[[noreturn]] void fail(parlance_status status, const std::string &message) {
    throw Error(status, message);
}

void set_last_error(const std::string &message) noexcept {
    try {
        tl_last_error = message;
    } catch (...) {
        tl_last_error.clear();
    }
}

// Takes the C string itself so the copy happens inside the try: callers on
// paths that are not wrapped in `guarded` (parlance_session_get_level) rely
// on this not throwing when memory is exhausted.
void set_last_error(const char *message) noexcept {
    try {
        tl_last_error = message ? message : "";
    } catch (...) {
        tl_last_error.clear();
    }
}

const char *last_error() { return tl_last_error.c_str(); }

bool utf8_valid(const char *s, size_t n) {
    const unsigned char *p = reinterpret_cast<const unsigned char *>(s);
    size_t i = 0;
    while (i < n) {
        unsigned c = p[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        size_t len;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + len > n) return false;
        for (size_t k = 1; k < len; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000)) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += len;
    }
    return true;
}

size_t utf8_decode(const std::string &s, size_t i, uint32_t *cp) {
    const unsigned char *p = reinterpret_cast<const unsigned char *>(s.data());
    const size_t n = s.size();
    unsigned c = p[i];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    size_t len;
    uint32_t v;
    if ((c & 0xE0) == 0xC0) {
        len = 2;
        v = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3;
        v = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4;
        v = c & 0x07;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    if (i + len > n) {
        *cp = 0xFFFD;
        return 1;
    }
    for (size_t k = 1; k < len; ++k) {
        if ((p[i + k] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        v = (v << 6) | (p[i + k] & 0x3F);
    }
    if ((len == 2 && v < 0x80) || (len == 3 && v < 0x800) || (len == 4 && v < 0x10000) || v > 0x10FFFF ||
        (v >= 0xD800 && v <= 0xDFFF)) {
        *cp = 0xFFFD;
        return 1;
    }
    *cp = v;
    return len;
}

void utf8_append(std::string &out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string utf8_sanitize(const std::string &s) {
    if (utf8_valid(s)) return s;
    std::string out;
    out.reserve(s.size() + 8);
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp;
        size_t len = utf8_decode(s, i, &cp);
        if (cp == 0xFFFD && len == 1 && static_cast<unsigned char>(s[i]) >= 0x80) {
            // Drop stray bytes rather than spraying replacement characters:
            // whisper can split a multi-byte character across tokens and lose
            // a piece when a decode is cut short.
        } else {
            out.append(s, i, len);
        }
        i += len;
    }
    return out;
}

size_t utf8_floor(const std::string &s, size_t pos) {
    if (pos >= s.size()) return s.size();
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) --pos;
    return pos;
}

std::string trim_ws(const std::string &s) {
    size_t b = 0, e = s.size();
    auto ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
    while (b < e && ws(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && ws(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string copy_utf8_arg(const char *s, const char *what) {
    if (!s) fail(PARLANCE_ERR_INVALID_ARGUMENT, std::string(what) + " is NULL");
    size_t n = std::strlen(s);
    if (!utf8_valid(s, n)) fail(PARLANCE_ERR_INVALID_ARGUMENT, std::string(what) + " is not valid UTF-8");
    return std::string(s, n);
}

LiveCounters &live_counters() {
    static LiveCounters c;
    return c;
}

} // namespace parlance

namespace {
std::atomic<int> g_faults[parlance::kFaultSites];
}

bool parlance::take_fault(int site) {
    if (site <= 0 || site >= kFaultSites) return false;
    std::atomic<int> &f = g_faults[site];
    int v = f.load(std::memory_order_relaxed);
    while (v > 0) {
        if (f.compare_exchange_weak(v, v - 1)) return true;
    }
    return false;
}

extern "C" void parlance_debug_inject_fault(int site, int count) {
    if (site <= 0 || site >= parlance::kFaultSites) return;
    g_faults[site].store(count < 0 ? 0 : count);
}

extern "C" void parlance_debug_get_counts(parlance_debug_counts *out) {
    if (!out) return;
    auto &c = parlance::live_counters();
    out->engines = c.engines.load();
    out->sessions = c.sessions.load();
    out->events = c.events.load();
    out->jobs = c.jobs.load();
    out->models = c.models.load();
    out->handles = c.handles.load();
    out->commits = c.commits.load();
    out->parked_polls = c.parked_polls.load();
}
