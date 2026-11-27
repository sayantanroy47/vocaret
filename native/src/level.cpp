#include "level.h"

#include <algorithm>
#include <cmath>

namespace parlance {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr float kRmsFloorDb = -60.0f;   // maps to 0
constexpr float kBandFloorDb = -72.0f;  // band energies sit lower than broadband RMS
constexpr float kBandRangeDb = 66.0f;
constexpr float kAttackMs = 30.0f;
constexpr float kReleaseMs = 140.0f;
constexpr float kPeakReleasePerSec = 0.6f; // in 0..1 units

inline float db_to_unit(float db, float floor_db, float range_db) {
    float v = (db - floor_db) / range_db;
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

inline float smooth(float prev, float target, float dt_ms) {
    float tau = target > prev ? kAttackMs : kReleaseMs;
    float a = 1.0f - std::exp(-dt_ms / tau);
    return prev + a * (target - prev);
}
} // namespace

void Biquad::set_bandpass(double fs, double f0, double q) {
    // RBJ cookbook, constant 0 dB peak gain.
    double w0 = 2 * kPi * f0 / fs;
    double alpha = std::sin(w0) / (2 * q);
    double a0 = 1 + alpha;
    b0 = static_cast<float>(alpha / a0);
    b1 = 0;
    b2 = static_cast<float>(-alpha / a0);
    a1 = static_cast<float>(-2 * std::cos(w0) / a0);
    a2 = static_cast<float>((1 - alpha) / a0);
    reset();
}

void Biquad::set_highpass(double fs, double f0, double q) {
    double w0 = 2 * kPi * f0 / fs;
    double alpha = std::sin(w0) / (2 * q);
    double c = std::cos(w0);
    double a0 = 1 + alpha;
    b0 = static_cast<float>((1 + c) / 2 / a0);
    b1 = static_cast<float>(-(1 + c) / a0);
    b2 = b0;
    a1 = static_cast<float>(-2 * c / a0);
    a2 = static_cast<float>((1 - alpha) / a0);
    reset();
}

void Biquad::set_lowpass(double fs, double f0, double q) {
    double w0 = 2 * kPi * f0 / fs;
    double alpha = std::sin(w0) / (2 * q);
    double c = std::cos(w0);
    double a0 = 1 + alpha;
    b0 = static_cast<float>((1 - c) / 2 / a0);
    b1 = static_cast<float>((1 - c) / a0);
    b2 = b0;
    a1 = static_cast<float>(-2 * c / a0);
    a2 = static_cast<float>((1 - alpha) / a0);
    reset();
}

void LevelMeter::configure(int sample_rate) {
    rate_ = sample_rate;
    // 8 log-spaced centres 80 Hz .. 7.6 kHz (ratio ~1.917, about 0.94 octave).
    const double f_lo = 80.0, f_hi = 7600.0;
    for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) {
        double f = f_lo * std::pow(f_hi / f_lo, k / double(PARLANCE_LEVEL_BANDS - 1));
        band_on_[k] = f < 0.46 * sample_rate;
        if (band_on_[k]) filt_[k].set_bandpass(sample_rate, f, 1.5);
    }
    reset();
}

void LevelMeter::reset() {
    rms = 0;
    peak = 0;
    for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) {
        bands[k] = 0;
        filt_[k].reset();
    }
}

void LevelMeter::process(const float *x, size_t n) {
    if (n == 0) return;
    double sum = 0;
    float pk = 0;
    double bsum[PARLANCE_LEVEL_BANDS] = {};
    for (size_t i = 0; i < n; ++i) {
        float v = x[i];
        sum += double(v) * v;
        float a = std::fabs(v);
        if (a > pk) pk = a;
        for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) {
            float y = filt_[k].run(v);
            bsum[k] += double(y) * y;
        }
    }
    // Guard against denormals/NaN creeping into the filter state.
    for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) {
        if (!std::isfinite(filt_[k].z1) || !std::isfinite(filt_[k].z2)) filt_[k].reset();
        if (std::fabs(filt_[k].z1) < 1e-20f) filt_[k].z1 = 0;
        if (std::fabs(filt_[k].z2) < 1e-20f) filt_[k].z2 = 0;
    }
    const float dt_ms = 1000.0f * float(n) / float(rate_);
    float rms_db = 10.0f * std::log10(float(sum / n) + 1e-12f);
    rms = smooth(rms, db_to_unit(rms_db, kRmsFloorDb, -kRmsFloorDb), dt_ms);

    float pk_unit = db_to_unit(20.0f * std::log10(pk + 1e-9f), kRmsFloorDb, -kRmsFloorDb);
    if (pk_unit >= peak) {
        peak = pk_unit;
    } else {
        peak = std::max(pk_unit, peak - kPeakReleasePerSec * dt_ms / 1000.0f);
    }
    for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) {
        if (!band_on_[k]) {
            bands[k] = 0;
            continue;
        }
        // x2: a full-scale sine centred in the band reads ~0 dB.
        float db = 10.0f * std::log10(float(2.0 * bsum[k] / n) + 1e-12f);
        bands[k] = smooth(bands[k], db_to_unit(db, kBandFloorDb, kBandRangeDb), dt_ms);
    }
}

void LevelSnapshot::publish(const LevelMeter &m) {
    uint32_t s = seq_.load(std::memory_order_relaxed);
    seq_.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    rms_.store(m.rms, std::memory_order_relaxed);
    peak_.store(m.peak, std::memory_order_relaxed);
    for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) bands_[k].store(m.bands[k], std::memory_order_relaxed);
    seq_.store(s + 2, std::memory_order_release);
}

void LevelSnapshot::clear() {
    LevelMeter zero;
    publish(zero);
}

void LevelSnapshot::read(float *rms, float *peak, float *bands) const {
    for (int attempt = 0; attempt < 4; ++attempt) {
        uint32_t s1 = seq_.load(std::memory_order_acquire);
        *rms = rms_.load(std::memory_order_relaxed);
        *peak = peak_.load(std::memory_order_relaxed);
        for (int k = 0; k < PARLANCE_LEVEL_BANDS; ++k) bands[k] = bands_[k].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        uint32_t s2 = seq_.load(std::memory_order_relaxed);
        if (s1 == s2 && (s1 & 1u) == 0) return;
    }
    // Bounded: a writer kept racing us; the values read are individually
    // valid and at most one publish apart.
}

} // namespace parlance
