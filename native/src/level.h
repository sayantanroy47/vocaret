// Live level for microphone UIs: RMS, peak and 8 log-spaced band energies,
// computed on the caller's thread inside push_audio. O(n), no allocation.
#pragma once

#include "parlance.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace parlance {

struct Biquad {
    float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1 = 0, z2 = 0;
    void set_bandpass(double fs, double f0, double q);
    void set_highpass(double fs, double f0, double q);
    void set_lowpass(double fs, double f0, double q);
    inline float run(float x) {
        // Transposed direct form II.
        float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void reset() { z1 = z2 = 0; }
};

class LevelMeter {
public:
    void configure(int sample_rate);
    void reset();
    void process(const float *x, size_t n);

    float rms = 0;   // 0..1
    float peak = 0;  // 0..1
    float bands[PARLANCE_LEVEL_BANDS] = {};

private:
    int rate_ = 16000;
    Biquad filt_[PARLANCE_LEVEL_BANDS];
    bool band_on_[PARLANCE_LEVEL_BANDS] = {};
};

// Single-writer (writers are serialised by the session's input mutex),
// many-reader snapshot. Readers retry a bounded number of times; every field
// is an atomic so even a torn read is well defined. Wait-free for readers.
class LevelSnapshot {
public:
    LevelSnapshot() {
        for (auto &b : bands_) b.store(0.0f, std::memory_order_relaxed);
    }
    void publish(const LevelMeter &m);
    void clear();
    void read(float *rms, float *peak, float *bands) const;

private:
    std::atomic<uint32_t> seq_{0};
    std::atomic<float> rms_{0};
    std::atomic<float> peak_{0};
    std::atomic<float> bands_[PARLANCE_LEVEL_BANDS];
};

} // namespace parlance
