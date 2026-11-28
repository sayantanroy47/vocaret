#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace parlance {

// Physical CPU cores (falls back to logical cores, then 4).
int physical_cores();

// Performance cores: on a hybrid CPU (Intel P and E cores, Apple Silicon,
// Arm big.LITTLE) the fast ones; on any other CPU the same as
// physical_cores().
int performance_cores();

// Compute threads per decode when the host does not set num_threads.
// ggml gives every thread the same share of the work and waits for the
// slowest, so a thread on an efficiency core (roughly half the speed) holds
// the others back: performance cores alone win as soon as there are at least
// half as many of them as the threads all cores would give. `cap` is the
// most threads ever used (8).
int default_compute_threads(int physical, int performance, int cap);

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
