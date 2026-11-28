#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace parlance {

// Physical CPU cores (falls back to logical cores, then 4).
int physical_cores();

// The x86 instruction sets a build with PARLANCE_X86_BASELINE = `baseline`
// ("avx2", "avx" or "sse4") needs and this CPU (or the OS, for the AVX
// register state) does not provide, e.g. "AVX2, FMA". Empty when the CPU can
// run the build, for an unknown baseline name, and on other architectures.
std::string missing_cpu_features(const char *baseline);

// Opens a file given as UTF-8 (wide API on Windows). nullptr on failure.
std::FILE *fopen_utf8(const std::string &path, const char *mode);
// File size in bytes, or -1 when the file cannot be opened.
int64_t file_size_utf8(const std::string &path);

} // namespace parlance
