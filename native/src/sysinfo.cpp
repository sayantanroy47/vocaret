#include <cstdio>

#include "sysinfo.h"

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

namespace parlance {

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
