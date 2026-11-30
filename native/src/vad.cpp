#include "vad.h"

#include "common.h"
#include "log.h"
#include "sysinfo.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#if VOCARET_HAVE_WHISPER
#include "whisper.h"
#endif

namespace vocaret {

// --------------------------------------------------------------- VadGain ----

bool VadGain::enabled() {
    static const bool on = [] {
        const char *e = std::getenv("VOCARET_VAD_GAIN");
        return !(e && e[0] == '0');
    }();
    return on;
}

void VadGain::apply(const float *x, int n_frames, int frame, float *out) {
    const float decay = kDecayDbPerSecond * float(frame) / 16000.0f;
    for (int f = 0; f < n_frames; ++f) {
        const float *in = x + size_t(f) * size_t(frame);
        float *o = out + size_t(f) * size_t(frame);
        float peak = 0.0f;
        for (int i = 0; i < frame; ++i) peak = std::max(peak, std::fabs(in[i]));
        const float peak_db = 20.0f * std::log10(peak + 1e-9f);
        ref_db_ = std::max(peak_db, std::max(ref_db_ - decay, kStartDb));
        const float gain_db = std::min(kMaxGainDb, std::max(0.0f, kTargetDb - ref_db_));
        const float g = std::pow(10.0f, gain_db / 20.0f);
        for (int i = 0; i < frame; ++i) o[i] = in[i] * g;
    }
}

// ------------------------------------------------------------- EnergyVad ----

namespace {
constexpr int kFft = 512;
constexpr double kPi = 3.14159265358979323846;
constexpr float kSnrMidDb = 10.0f;     // SNR giving p = 0.5
constexpr float kSnrSlopeDb = 2.5f;
// Absolute gate: a frame below it is never confident speech. Before any
// clear speech it is -62 dBFS; afterwards it follows the speech level
// (38 dB under the loudest recent voiced frame, within -78..-50), so quiet
// recordings (FLEURS has whole clips of speech at -60 dBFS) still pass while
// room noise under normal-level speech does not.
constexpr float kAbsGateDb = -62.0f;
constexpr float kGateBelowPeakDb = 38.0f;
constexpr float kGateMinDb = -78.0f;
constexpr float kGateMaxDb = -50.0f;
constexpr float kPeakDecayDbPerFrame = 0.01f; // 0.5 dB/s
constexpr float kVoicedFlatness = 0.30f;
constexpr int kNoisyRunFrames = 150;   // 3 s of high-SNR noise-like frames
constexpr int kAdoptFrames = 10;       // first 200 ms
constexpr float kAdoptBelowDb = -38.0f;

inline float sigmoid(float x) { return 1.0f / (1.0f + std::exp(-x)); }
} // namespace

EnergyVad::EnergyVad() {
    hp_.set_highpass(kSampleRate, 120.0, 0.707);
    lp_.set_lowpass(kSampleRate, 4000.0, 0.707);
    window_.resize(kFrame);
    for (int i = 0; i < kFrame; ++i) window_[i] = float(0.5 - 0.5 * std::cos(2 * kPi * i / (kFrame - 1)));
    re_.resize(kFft);
    im_.resize(kFft);
    reset();
}

void EnergyVad::reset() {
    hp_.reset();
    lp_.reset();
    floor_db_ = -70.0f;
    frames_seen_ = 0;
    prev_prob_ = 0;
    noisy_run_ = 0;
    peak_db_ = -200.0f;
}

void EnergyVad::fft_power(const float *x, float *power) {
    for (int i = 0; i < kFft; ++i) {
        re_[i] = i < kFrame ? x[i] * window_[i] : 0.0f;
        im_[i] = 0.0f;
    }
    // In-place iterative radix-2.
    for (int i = 1, j = 0; i < kFft; ++i) {
        int bit = kFft >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re_[i], re_[j]);
            std::swap(im_[i], im_[j]);
        }
    }
    for (int len = 2; len <= kFft; len <<= 1) {
        double ang = -2 * kPi / len;
        float wr = float(std::cos(ang)), wi = float(std::sin(ang));
        for (int i = 0; i < kFft; i += len) {
            float cr = 1, ci = 0;
            for (int k = 0; k < len / 2; ++k) {
                int a = i + k, b = i + k + len / 2;
                float tr = re_[b] * cr - im_[b] * ci;
                float ti = re_[b] * ci + im_[b] * cr;
                re_[b] = re_[a] - tr;
                im_[b] = im_[a] - ti;
                re_[a] += tr;
                im_[a] += ti;
                float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
    for (int k = 0; k <= kFft / 2; ++k) power[k] = re_[k] * re_[k] + im_[k] * im_[k];
}

float EnergyVad::frame_prob(const float *x, bool *voiced_out) {
    double sum = 0;
    for (int i = 0; i < kFrame; ++i) {
        float y = lp_.run(hp_.run(x[i]));
        sum += double(y) * y;
    }
    if (std::fabs(hp_.z1) < 1e-20f) hp_.z1 = 0;
    if (std::fabs(hp_.z2) < 1e-20f) hp_.z2 = 0;
    if (std::fabs(lp_.z1) < 1e-20f) lp_.z1 = 0;
    if (std::fabs(lp_.z2) < 1e-20f) lp_.z2 = 0;
    if (!std::isfinite(hp_.z1) || !std::isfinite(lp_.z1)) {
        hp_.reset();
        lp_.reset();
    }
    const float e_db = 10.0f * std::log10(float(sum / kFrame) + 1e-10f);

    // Spectral flatness over 200 Hz .. 4 kHz.
    float power[kFft / 2 + 1];
    fft_power(x, power);
    const int k0 = 200 * kFft / kSampleRate, k1 = 4000 * kFft / kSampleRate;
    double log_sum = 0, lin_sum = 0;
    for (int k = k0; k <= k1; ++k) {
        double p = double(power[k]) + 1e-12;
        log_sum += std::log(p);
        lin_sum += p;
    }
    const int nb = k1 - k0 + 1;
    const float flatness = float(std::exp(log_sum / nb) / (lin_sum / nb));
    const bool voiced = flatness < kVoicedFlatness;
    *voiced_out = voiced;

    // The floor starts low (-70 dBFS) so that sound present from the very
    // first sample is detected; quiet, noise-like room tone at the start of a
    // session is adopted as the floor directly.
    if (frames_seen_ < kAdoptFrames && !voiced && e_db < kAdoptBelowDb) floor_db_ = std::max(floor_db_, e_db);
    ++frames_seen_;
    float snr = e_db - floor_db_;
    noisy_run_ = (snr > 6.0f && !voiced) ? noisy_run_ + 1 : 0;

    // Adaptive noise floor: falls fast, rises slowly while speech-like, and
    // quickly through sustained (> 3 s) high-SNR noise-like stretches such as
    // a fan switching on. Shorter noise bursts still count as speech.
    if (e_db < floor_db_) {
        floor_db_ += 0.25f * (e_db - floor_db_);
    } else {
        float tau_ms;
        if (snr < 6.0f) tau_ms = 1500.0f;
        else if (noisy_run_ > kNoisyRunFrames) tau_ms = 350.0f;
        else if (voiced) tau_ms = 12000.0f;
        else tau_ms = 4000.0f;
        floor_db_ += (20.0f / tau_ms) * (e_db - floor_db_);
    }
    floor_db_ = std::min(-10.0f, std::max(-95.0f, floor_db_));

    float p = sigmoid((snr - kSnrMidDb) / kSnrSlopeDb);
    if (voiced && snr > 15.0f && e_db > peak_db_) peak_db_ = e_db;
    else peak_db_ -= kPeakDecayDbPerFrame;
    const float gate = peak_db_ < -150.0f ? kAbsGateDb
                                          : std::min(kGateMaxDb, std::max(kGateMinDb, peak_db_ - kGateBelowPeakDb));
    if (e_db < gate) p *= 0.2f;
    p = 0.7f * p + 0.3f * prev_prob_;
    prev_prob_ = p;
    return p;
}

bool EnergyVad::process(const float *x, int n_frames, float *probs) {
    voiced_.resize(static_cast<size_t>(std::max(0, n_frames)));
    for (int f = 0; f < n_frames; ++f) {
        bool v = false;
        probs[f] = frame_prob(x + size_t(f) * kFrame, &v);
        voiced_[static_cast<size_t>(f)] = v ? 1 : 0;
    }
    return true;
}

// ------------------------------------------------------------- SileroVad ----

#if VOCARET_HAVE_WHISPER
namespace {
struct MemReader {
    const uint8_t *data;
    size_t size;
    size_t pos;
};
size_t mem_read(void *ctx, void *out, size_t n) {
    auto *r = static_cast<MemReader *>(ctx);
    size_t take = std::min(n, r->size - r->pos);
    std::memcpy(out, r->data + r->pos, take);
    if (take < n) std::memset(static_cast<uint8_t *>(out) + take, 0, n - take);
    r->pos += take;
    return take;
}
bool mem_eof(void *ctx) {
    auto *r = static_cast<MemReader *>(ctx);
    return r->pos >= r->size;
}
void mem_close(void *) {}

whisper_vad_context *make_ctx(const SileroModelData &model) {
    MemReader reader{model.bytes.data(), model.bytes.size(), 0};
    whisper_model_loader loader;
    loader.context = &reader;
    loader.read = mem_read;
    loader.eof = mem_eof;
    loader.close = mem_close;
    whisper_vad_context_params p = whisper_vad_default_context_params();
    p.n_threads = 1; // runs on the ingest thread; no extra compute threads
    p.use_gpu = false;
    p.gpu_device = 0;
    ScopedDemoteBackendInfo demote;
    return whisper_vad_init_with_params(&loader, p);
}
} // namespace

std::unique_ptr<SileroVad> SileroVad::create(const std::shared_ptr<const SileroModelData> &model) {
    if (!model || model->bytes.empty()) return nullptr;
    whisper_vad_context *ctx = make_ctx(*model);
    if (!ctx) return nullptr;
    std::unique_ptr<SileroVad> v(new SileroVad());
    v->ctx_ = ctx;
    // Probe the window size: n_window samples per probability.
    std::vector<float> zeros(512 * 4, 0.0f);
    {
        ScopedDemoteBackendInfo demote;
        if (!whisper_vad_detect_speech(ctx, zeros.data(), int(zeros.size()))) return nullptr;
    }
    int n = whisper_vad_n_probs(ctx);
    if (n <= 0) return nullptr;
    v->frame_ = int(zeros.size()) / n;
    if (v->frame_ <= 0 || v->frame_ * n != int(zeros.size())) v->frame_ = 512;
    whisper_vad_reset_state(ctx);
    return v;
}

SileroVad::~SileroVad() {
    if (ctx_) whisper_vad_free(ctx_);
}

bool SileroVad::process(const float *x, int n_frames, float *probs) {
    if (n_frames <= 0) return true;
    if (take_fault(kFaultVad)) return false; // tests: the model could not be run
    ScopedDemoteBackendInfo demote;
    if (!whisper_vad_detect_speech_no_reset(ctx_, x, n_frames * frame_)) return false;
    const int n = whisper_vad_n_probs(ctx_);
    const float *p = whisper_vad_probs(ctx_);
    for (int i = 0; i < n_frames; ++i) probs[i] = (i < n && p) ? p[i] : 0.0f;
    return true;
}

void SileroVad::reset() { whisper_vad_reset_state(ctx_); }
void SileroVad::reset_utterance() { whisper_vad_reset_state(ctx_); }

#if VOCARET_HAVE_EMBEDDED_SILERO
} // namespace vocaret
extern const unsigned char vocaret_silero_v620[];
extern const unsigned long long vocaret_silero_v620_size;
namespace vocaret {

std::shared_ptr<const SileroModelData> embedded_silero_model() {
    static const std::shared_ptr<const SileroModelData> model = []() -> std::shared_ptr<const SileroModelData> {
        auto data = std::make_shared<SileroModelData>();
        data->bytes.assign(vocaret_silero_v620, vocaret_silero_v620 + vocaret_silero_v620_size);
        std::shared_ptr<const SileroModelData> cdata = data;
        return SileroVad::create(cdata) ? cdata : nullptr;
    }();
    return model;
}
#else
std::shared_ptr<const SileroModelData> embedded_silero_model() { return nullptr; }
#endif

std::shared_ptr<const SileroModelData> load_silero_model(const std::string &path) {
    std::FILE *f = fopen_utf8(path, "rb");
    if (!f) fail(VOCARET_ERR_MODEL_NOT_FOUND, "cannot open VAD model '" + path + "'");
    auto data = std::make_shared<SileroModelData>();
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        data->bytes.insert(data->bytes.end(), buf, buf + n);
        if (data->bytes.size() > (64u << 20)) {
            std::fclose(f);
            fail(VOCARET_ERR_MODEL_INVALID, "VAD model '" + path + "' is implausibly large");
        }
    }
    std::fclose(f);
    if (data->bytes.size() < 1024) fail(VOCARET_ERR_MODEL_INVALID, "VAD model '" + path + "' is too small");
    // Silero ggml files start with the magic 'ggml' (0x67676d6c, little endian).
    uint32_t magic = 0;
    std::memcpy(&magic, data->bytes.data(), 4);
    if (magic != 0x67676d6cu) fail(VOCARET_ERR_MODEL_INVALID, "VAD model '" + path + "' is not a ggml file");
    std::shared_ptr<const SileroModelData> cdata = data;
    auto probe = SileroVad::create(cdata);
    if (!probe) fail(VOCARET_ERR_MODEL_INVALID, "VAD model '" + path + "' could not be instantiated");
    return cdata;
}

#else

std::unique_ptr<SileroVad> SileroVad::create(const std::shared_ptr<const SileroModelData> &) { return nullptr; }
SileroVad::~SileroVad() = default;
bool SileroVad::process(const float *, int, float *) { return false; }
void SileroVad::reset() {}
void SileroVad::reset_utterance() {}
std::shared_ptr<const SileroModelData> embedded_silero_model() { return nullptr; }
std::shared_ptr<const SileroModelData> load_silero_model(const std::string &path) {
    if (file_size_utf8(path) < 0) fail(VOCARET_ERR_MODEL_NOT_FOUND, "cannot open VAD model '" + path + "'");
    fail(VOCARET_ERR_UNSUPPORTED, "this build has no whisper.cpp backend, so no Silero VAD");
}

#endif

} // namespace vocaret
