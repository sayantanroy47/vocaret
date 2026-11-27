#include "resampler.h"

#include <algorithm>
#include <cmath>

namespace parlance {

namespace {
constexpr double kPi = 3.14159265358979323846;

double bessel_i0(double x) {
    double sum = 1.0, term = 1.0, half = x / 2.0;
    for (int k = 1; k < 64; ++k) {
        term *= (half / k) * (half / k);
        sum += term;
        if (term < sum * 1e-12) break;
    }
    return sum;
}
} // namespace

void Resampler::configure(int in_rate, int out_rate) {
    in_rate_ = in_rate;
    out_rate_ = out_rate;
    if (passthrough()) {
        table_.clear();
        reset();
        return;
    }
    // Cutoff a little below the lower Nyquist; beta 8.6 gives ~-85 dB stopband.
    const double rolloff = 0.92;
    scale_ = std::min(1.0, double(out_rate) / double(in_rate)) * rolloff;
    zero_crossings_ = 16;
    table_res_ = 256;
    half_width_ = zero_crossings_ / scale_;
    const double beta = 8.6;
    const double i0b = bessel_i0(beta);
    const int n = zero_crossings_ * table_res_ + 2;
    table_.assign(static_cast<size_t>(n), 0.0f);
    for (int j = 0; j < n; ++j) {
        double u = double(j) / table_res_;
        if (u >= zero_crossings_) {
            table_[j] = 0.0f;
            continue;
        }
        double sinc = (j == 0) ? 1.0 : std::sin(kPi * u) / (kPi * u);
        double r = u / zero_crossings_;
        double w = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
        table_[j] = static_cast<float>(sinc * w);
    }
    reset();
}

void Resampler::reset() {
    hist_.clear();
    base_ = 0;
    total_in_ = 0;
    out_count_ = 0;
    ipos_ = 0;
    frac_ = 0;
    if (!passthrough()) {
        // Virtual zeros before the first sample so the first outputs have
        // their full left context.
        const int64_t pad = static_cast<int64_t>(std::ceil(half_width_)) + 1;
        hist_.assign(static_cast<size_t>(pad), 0.0f);
        base_ = -pad;
    }
}

inline float Resampler::kernel(double u) const {
    u = std::fabs(u);
    double pos = u * table_res_;
    int64_t i = static_cast<int64_t>(pos);
    if (i >= static_cast<int64_t>(table_.size()) - 1) return 0.0f;
    float f = static_cast<float>(pos - double(i));
    return table_[static_cast<size_t>(i)] + f * (table_[static_cast<size_t>(i) + 1] - table_[static_cast<size_t>(i)]);
}

void Resampler::emit(std::vector<float> &out, int64_t limit_index) {
    // limit_index: one past the last input index usable as right context.
    const int64_t hw = static_cast<int64_t>(std::ceil(half_width_));
    while (true) {
        const double t = double(ipos_) + double(frac_) / out_rate_;
        const int64_t k_hi = ipos_ + hw;
        if (k_hi >= limit_index) break;
        const int64_t k_lo = std::max<int64_t>(ipos_ - hw, base_);
        double acc = 0.0;
        for (int64_t k = k_lo; k <= k_hi; ++k) {
            float h = kernel((t - double(k)) * scale_);
            if (h != 0.0f) acc += double(hist_[static_cast<size_t>(k - base_)]) * h;
        }
        out.push_back(static_cast<float>(acc * scale_));
        ++out_count_;
        frac_ += in_rate_;
        ipos_ += frac_ / out_rate_;
        frac_ %= out_rate_;
    }
    // Drop history that no future output can reach.
    const int64_t keep_from = ipos_ - hw - 1;
    if (keep_from > base_ + 4096) {
        const size_t drop = static_cast<size_t>(keep_from - base_);
        hist_.erase(hist_.begin(), hist_.begin() + static_cast<std::ptrdiff_t>(drop));
        base_ = keep_from;
    }
}

void Resampler::process(const float *in, size_t n, std::vector<float> &out) {
    if (n == 0) return;
    if (passthrough()) {
        out.insert(out.end(), in, in + n);
        total_in_ += static_cast<int64_t>(n);
        return;
    }
    hist_.insert(hist_.end(), in, in + n);
    total_in_ += static_cast<int64_t>(n);
    emit(out, total_in_);
}

void Resampler::flush(std::vector<float> &out) {
    if (passthrough()) return;
    // Outputs owed: ceil(total_in * out / in).
    const int64_t owed = (total_in_ * out_rate_ + in_rate_ - 1) / in_rate_;
    const int64_t hw = static_cast<int64_t>(std::ceil(half_width_)) + 2;
    hist_.insert(hist_.end(), static_cast<size_t>(hw), 0.0f);
    const int64_t padded_end = total_in_ + hw;
    std::vector<float> tmp;
    emit(tmp, padded_end);
    const int64_t produced_before = out_count_ - static_cast<int64_t>(tmp.size());
    int64_t want = owed - produced_before;
    if (want < 0) want = 0;
    if (want > static_cast<int64_t>(tmp.size())) want = static_cast<int64_t>(tmp.size());
    out.insert(out.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(want));
    reset();
}

} // namespace parlance
