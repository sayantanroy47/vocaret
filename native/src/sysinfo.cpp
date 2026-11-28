#include <cstdio>

#include "sysinfo.h"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#define PARLANCE_X86 1
#if defined(_MSC_VER)
#include <immintrin.h>
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#else
#define PARLANCE_X86 0
#endif

namespace parlance {

#if PARLANCE_X86
namespace {

void cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
#if defined(_MSC_VER)
    int v[4] = {0, 0, 0, 0};
    __cpuidex(v, static_cast<int>(leaf), static_cast<int>(sub));
    for (int i = 0; i < 4; ++i) r[i] = static_cast<unsigned>(v[i]);
#else
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(leaf, sub, a, b, c, d);
    r[0] = a;
    r[1] = b;
    r[2] = c;
    r[3] = d;
#endif
}

// XCR0: which register states the OS saves. Only valid when CPUID reports
// OSXSAVE (the instruction faults otherwise).
uint64_t xcr0() {
#if defined(_MSC_VER)
    return _xgetbv(0);
#else
    unsigned eax = 0, edx = 0;
    __asm__ volatile(".byte 0x0f, 0x01, 0xd0" : "=a"(eax), "=d"(edx) : "c"(0)); // xgetbv, without -mxsave
    return (static_cast<uint64_t>(edx) << 32) | eax;
#endif
}

} // namespace
#endif

std::string missing_cpu_features(const char *baseline) {
#if PARLANCE_X86
    const std::string b = baseline ? baseline : "";
    const int level = b == "avx2" ? 2 : b == "avx" ? 1 : b == "sse4" ? 0 : -1;
    if (level < 0) return "";
    unsigned r[4] = {0, 0, 0, 0};
    cpuid(0, 0, r);
    const unsigned max_leaf = r[0];
    if (max_leaf < 1) return "SSE4.2";
    cpuid(1, 0, r);
    const unsigned ecx = r[2];
    const bool sse42 = (ecx & (1u << 20)) != 0;
    const bool fma = (ecx & (1u << 12)) != 0;
    const bool osxsave = (ecx & (1u << 27)) != 0;
    const bool avx = (ecx & (1u << 28)) != 0;
    const bool f16c = (ecx & (1u << 29)) != 0;
    // AVX needs the OS to save the XMM and YMM state (XCR0 bits 1 and 2).
    const bool ymm = osxsave && (xcr0() & 0x6) == 0x6;
    bool avx2 = false;
    if (max_leaf >= 7) {
        cpuid(7, 0, r);
        avx2 = (r[1] & (1u << 5)) != 0;
    }
    std::string missing;
    auto need = [&missing](bool have, const char *name) {
        if (have) return;
        if (!missing.empty()) missing += ", ";
        missing += name;
    };
    need(sse42, "SSE4.2");
    if (level >= 1) need(avx && ymm, "AVX");
    if (level >= 2) {
        need(avx2 && ymm, "AVX2");
        need(fma && ymm, "FMA");
        need(f16c && ymm, "F16C");
    }
    return missing;
#else
    (void)baseline;
    return "";
#endif
}

int default_compute_threads(int physical, int performance, int cap) {
    physical = std::max(1, physical);
    cap = std::max(1, cap);
    performance = std::max(1, std::min(performance, physical));
    const int all = std::min(physical, cap);
    if (performance >= physical) return all; // not a hybrid CPU
    const int fast = std::min(performance, cap);
    return 2 * fast >= all ? fast : all;
}

int performance_cores() {
    const int physical = physical_cores();
#if defined(_WIN32)
    // EfficiencyClass: higher is faster; every core has class 0 on a CPU with
    // one kind of core.
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0) return physical;
    std::vector<char> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
                                          reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len))
        return physical;
    int best = -1, count = 0;
    for (DWORD off = 0; off < len;) {
        auto *info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        if (info->Relationship == RelationProcessorCore) {
            const int cls = info->Processor.EfficiencyClass;
            if (cls > best) {
                best = cls;
                count = 0;
            }
            if (cls == best) ++count;
        }
        if (info->Size == 0) break;
        off += info->Size;
    }
    return count > 0 ? std::min(count, physical) : physical;
#elif defined(__APPLE__)
    int cores = 0;
    size_t sz = sizeof(cores);
    // perflevel0 is the performance level on Apple Silicon; absent on Intel Macs.
    if (sysctlbyname("hw.perflevel0.physicalcpu", &cores, &sz, nullptr, 0) == 0 && cores > 0)
        return std::min(cores, physical);
    return physical;
#elif defined(__linux__)
    // Intel hybrid: the kernel lists the P-core CPUs under the cpu_core PMU.
    if (std::FILE *f = std::fopen("/sys/devices/cpu_core/cpus", "r")) {
        char line[256] = {0};
        const bool ok = std::fgets(line, sizeof(line), f) != nullptr;
        std::fclose(f);
        if (ok) {
            // "0-11" or "0-3,8-11": count the CPUs, find the first one.
            int n = 0, first = -1;
            for (const char *p = line; *p;) {
                char *end = nullptr;
                const long a = std::strtol(p, &end, 10);
                if (end == p) break;
                long b = a;
                p = end;
                if (*p == '-') {
                    b = std::strtol(p + 1, &end, 10);
                    p = end;
                }
                if (b >= a) n += static_cast<int>(b - a + 1);
                if (first < 0) first = static_cast<int>(a);
                if (*p == ',') ++p;
                else break;
            }
            // Threads per P core (hyper-threading), from the first one's siblings.
            int siblings = 1;
            if (first >= 0) {
                char path[128];
                std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", first);
                if (std::FILE *s = std::fopen(path, "r")) {
                    char sl[128] = {0};
                    if (std::fgets(sl, sizeof(sl), s)) {
                        siblings = 1;
                        for (const char *q = sl; *q; ++q)
                            if (*q == ',' || *q == '-') ++siblings;
                    }
                    std::fclose(s);
                }
            }
            if (n > 0) return std::max(1, std::min(n / std::max(1, siblings), physical));
        }
    }
    // Arm big.LITTLE: cpu_capacity is highest on the big cores.
    {
        long best = -1;
        int count = 0;
        for (int cpu = 0; cpu < 1024; ++cpu) {
            char path[128];
            std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
            std::FILE *c = std::fopen(path, "r");
            if (!c) break;
            long cap = 0;
            const bool ok = std::fscanf(c, "%ld", &cap) == 1;
            std::fclose(c);
            if (!ok) continue;
            if (cap > best) {
                best = cap;
                count = 0;
            }
            if (cap == best) ++count;
        }
        if (count > 0) return std::min(count, physical);
    }
    return physical;
#else
    return physical;
#endif
}

int physical_cores() {
    int logical = static_cast<int>(std::thread::hardware_concurrency());
    if (logical <= 0) logical = 4;
#if defined(_WIN32)
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len > 0) {
        std::vector<char> buf(len);
        if (GetLogicalProcessorInformationEx(RelationProcessorCore,
                                             reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
                                             &len)) {
            int cores = 0;
            DWORD off = 0;
            while (off < len) {
                auto *info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
                if (info->Relationship == RelationProcessorCore) ++cores;
                off += info->Size;
            }
            if (cores > 0) return cores;
        }
    }
    return logical;
#elif defined(__APPLE__)
    int cores = 0;
    size_t sz = sizeof(cores);
    if (sysctlbyname("hw.physicalcpu", &cores, &sz, nullptr, 0) == 0 && cores > 0) return cores;
    return logical;
#elif defined(__linux__)
    // Count distinct (physical id, core id) pairs.
    std::FILE *f = std::fopen("/proc/cpuinfo", "r");
    if (!f) return logical;
    std::set<std::pair<int, int>> ids;
    int phys = 0, core = -1;
    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
        int v;
        if (std::sscanf(line, "physical id : %d", &v) == 1) phys = v;
        else if (std::sscanf(line, "core id : %d", &v) == 1) core = v;
        else if (line[0] == '\n') {
            if (core >= 0) ids.insert({phys, core});
            core = -1;
        }
    }
    if (core >= 0) ids.insert({phys, core});
    std::fclose(f);
    if (!ids.empty() && static_cast<int>(ids.size()) <= logical) return static_cast<int>(ids.size());
    return logical;
#else
    return logical;
#endif
}

std::FILE *fopen_utf8(const std::string &path, const char *mode) {
#if defined(_WIN32)
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
    if (n <= 0) return nullptr;
    std::wstring wpath(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, &wpath[0], n);
    std::wstring wmode;
    for (const char *m = mode; *m; ++m) wmode.push_back(static_cast<wchar_t>(*m));
    return _wfopen(wpath.c_str(), wmode.c_str());
#else
    return std::fopen(path.c_str(), mode);
#endif
}

int64_t file_size_utf8(const std::string &path) {
    std::FILE *f = fopen_utf8(path, "rb");
    if (!f) return -1;
    int64_t size = -1;
#if defined(_WIN32)
    if (_fseeki64(f, 0, SEEK_END) == 0) size = _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END) == 0) size = static_cast<int64_t>(ftello(f));
#endif
    std::fclose(f);
    return size;
}

} // namespace parlance
