#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace parlance {

// Physical CPU cores (falls back to logical cores, then 4).
int physical_cores();

// Opens a file given as UTF-8 (wide API on Windows). nullptr on failure.
std::FILE *fopen_utf8(const std::string &path, const char *mode);
// File size in bytes, or -1 when the file cannot be opened.
int64_t file_size_utf8(const std::string &path);

} // namespace parlance
