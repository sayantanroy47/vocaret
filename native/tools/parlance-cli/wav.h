#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct WavData {
    int sample_rate = 0;
    int channels = 0;
    std::vector<float> mono; // downmixed, [-1, 1]
};

// Reads 16/24/32-bit PCM or 32-bit float WAV (any rate, any channel count).
bool read_wav(const std::string &path, WavData &out, std::string &error);
