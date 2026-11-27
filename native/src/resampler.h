// Streaming band-limited resampler (any rate -> 16 kHz). Kaiser-windowed
// sinc with a finely sampled, linearly interpolated kernel table, so every
// rational and irrational ratio is handled by one code path. Exact timeline:
// output n corresponds to input position n * in_rate / out_rate.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace parlance {

class Resampler {
public:
    void configure(int in_rate, int out_rate);
    void reset();
    bool passthrough() const { return in_rate_ == out_rate_; }
    // Appends resampled samples to `out`.
    void process(const float *in, size_t n, std::vector<float> &out);
    // Emits the outputs still owed for all input seen so far (zero-padded).
    void flush(std::vector<float> &out);
    int in_rate() const { return in_rate_; }

private:
    float kernel(double u) const;
    void emit(std::vector<float> &out, int64_t limit_index);

    int in_rate_ = 16000;
    int out_rate_ = 16000;
    double scale_ = 1.0;   // cutoff relative to the input Nyquist
    double half_width_ = 0; // in input samples
    int zero_crossings_ = 16;
    int table_res_ = 256;   // table entries per zero crossing
    std::vector<float> table_;

    std::vector<float> hist_; // input samples, hist_[0] has absolute index base_
    int64_t base_ = 0;
    int64_t total_in_ = 0;   // absolute index one past the last input sample
    int64_t out_count_ = 0;  // outputs emitted
    int64_t ipos_ = 0;       // integer input position of the next output
    int64_t frac_ = 0;       // fractional part, in units of 1/out_rate
};

} // namespace parlance
