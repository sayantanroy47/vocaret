// Voice activity detection on 16 kHz mono audio.
//   EnergyVad: always available. Band-limited log energy against an adaptive
//              noise floor, with a spectral-flatness check so stationary
//              noise (fans, hiss) is absorbed into the floor quickly.
//   SileroVad: whisper.cpp's streaming Silero VAD (one context per session).
#pragma once

#include "level.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct whisper_vad_context;

namespace vocaret {

class Vad {
public:
    virtual ~Vad() = default;
    virtual int frame_samples() const = 0;
    // probs[i] = speech probability of frame i (n_frames * frame_samples samples).
    virtual bool process(const float *x, int n_frames, float *probs) = 0;
    virtual void reset() = 0;
    // Reset between utterances (Silero recommends clearing the LSTM state).
    virtual void reset_utterance() {}
    // Per-frame "voiced" flags (harmonic spectrum) for the last process()
    // call, or nullptr if this VAD does not compute them.
    virtual const uint8_t *voiced() const { return nullptr; }
};

class EnergyVad : public Vad {
public:
    EnergyVad();
    int frame_samples() const override { return kFrame; }
    bool process(const float *x, int n_frames, float *probs) override;
    void reset() override;
    // The absolute gate follows the loudest recent speech; a new utterance
    // may be much quieter (another speaker, another clip: FLEURS levels range
    // from -65 to -29 dBFS) and must not be blanked until that decays.
    void reset_utterance() override { peak_db_ = -200.0f; }
    const uint8_t *voiced() const override { return voiced_.data(); }

    static constexpr int kFrame = 320; // 20 ms

private:
    float frame_prob(const float *x, bool *voiced);
    std::vector<uint8_t> voiced_;
    void fft_power(const float *x, float *power_out);

    Biquad hp_, lp_;
    float floor_db_ = -70.0f;
    int frames_seen_ = 0;
    float prev_prob_ = 0;
    int noisy_run_ = 0;
    float peak_db_ = -200.0f; // loudest recent voiced speech (sets the absolute gate)
    std::vector<float> window_;
    std::vector<float> re_, im_;
};

// Level for the Silero VAD. Silero misses speech whose loud samples are
// below about -60 dBFS (a far or badly set microphone), where the recogniser
// still reads it. VadGain raises such input for the VAD only; the audio that
// is decoded is not touched. The loudest recent sample is aimed at
// -20 dBFS, with at most +24 dB. A frame's own peak counts before its gain is
// chosen, so normal speech and clicks are never raised and nothing clips;
// after loud input the gain comes back at 3 dB a second.
class VadGain {
public:
    // out = x with the gain applied, frame by frame (n_frames * frame samples).
    void apply(const float *x, int n_frames, int frame, float *out);
    void reset() { ref_db_ = kStartDb; }
    static bool enabled(); // VOCARET_VAD_GAIN=0 turns it off (measurements)

    static constexpr float kTargetDb = -20.0f;
    static constexpr float kMaxGainDb = 24.0f;
    static constexpr float kDecayDbPerSecond = 3.0f;
    // A session starts as if the input were quiet: the first loud frame sets the level.
    static constexpr float kStartDb = kTargetDb - kMaxGainDb;

private:
    float ref_db_ = kStartDb; // loudest recent sample, decaying
};

// Holds the raw bytes of a ggml Silero model, shared by every session.
struct SileroModelData {
    std::vector<uint8_t> bytes;
};

class SileroVad : public Vad {
public:
    // Returns nullptr if the model cannot be instantiated.
    static std::unique_ptr<SileroVad> create(const std::shared_ptr<const SileroModelData> &model);
    ~SileroVad() override;
    int frame_samples() const override { return frame_; }
    bool process(const float *x, int n_frames, float *probs) override;
    void reset() override;
    void reset_utterance() override;

private:
    SileroVad() = default;
    whisper_vad_context *ctx_ = nullptr;
    int frame_ = 512;
};

// Validates a Silero model by instantiating it once. Throws vocaret::Error.
std::shared_ptr<const SileroModelData> load_silero_model(const std::string &path);
// The Silero v6.2.0 model compiled into the library (assets/), shared by every
// engine; nullptr in builds without it (VOCARET_WHISPER=OFF).
std::shared_ptr<const SileroModelData> embedded_silero_model();

} // namespace vocaret
