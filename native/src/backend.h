// Backend interface: one loaded model, decoded from up to
// max_parallel_decodes worker threads at once. Backends are thin: they turn a
// window of 16 kHz audio into timed tokens. Streaming, stabilisation, quality
// fallbacks and guards live above (decode.cpp) and are shared by every
// backend, so the FakeBackend exercises exactly the production machinery.
#pragma once

#include "vocaret.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace vocaret {

class LogSink;

// Immutable context snapshot (vocaret_session_set_context swaps these).
struct ContextSnapshot {
    uint64_t id = 0;                 // unique per snapshot, process-wide
    std::string preceding_tail;      // tail of preceding_text (<= 2 KiB)
    std::vector<std::string> vocab;  // non-empty terms
    float boost = 0;                 // effective logit boost (<= 0: prompt only)
};

struct DecodeParams {
    const float *samples = nullptr;  // 16 kHz mono window
    size_t n_samples = 0;
    int32_t window_offset_ms = 0;    // window start within the utterance (< 0: left context from before it)
    uint32_t utterance_id = 0;       // the session's utterance (1, 2, ...); 0 when unknown
    std::string language;            // "" only for English-only models
    // After decoding, also score the window's language over these candidates.
    std::vector<std::string> detect_candidates;
    std::shared_ptr<const ContextSnapshot> context;
    std::string committed_text;      // earlier text of this utterance (prompt priority)
    bool beam = false;
    int beam_size = 5;
    bool temperature_fallback = false;
    bool token_timestamps = false;
    bool elastic_audio_ctx = true;
    bool final_pass = false;         // COMMIT/FINAL (not a PARTIAL): the vocabulary search may widen
    int n_threads = 4;
    const std::atomic<bool> *abort = nullptr;
};

struct TokenOut {
    std::string text;   // raw token bytes (may split a UTF-8 sequence)
    float p = 1.0f;
    float plog = 0.0f;
    int32_t t0_ms = -1; // window-relative, -1 = unknown
    int32_t t1_ms = -1;
};

struct SegmentOut {
    int32_t t0_ms = 0; // window-relative
    int32_t t1_ms = 0;
    float no_speech_prob = 0;
    std::vector<TokenOut> tokens;
};

struct DecodeOutput {
    std::vector<SegmentOut> segments;
    std::vector<std::pair<std::string, float>> lang_probs; // over detect_candidates, renormalised
    bool aborted = false;
    bool failed = false;
    std::string error;
    double decode_ms = 0;
    int audio_ctx = 0;   // encoder context actually used (0 = full)
    int encoder_passes = 0; // > 1: whisper re-encoded a later part (no language estimate then)
};

// Language-ID pre-pass: encoder only (no transcription), on a short slice.
struct DetectParams {
    const float *samples = nullptr; // 16 kHz
    size_t n_samples = 0;
    std::vector<std::string> candidates;
    int audio_ctx = 0;              // encoder positions (20 ms each); 0 = full context
    int n_threads = 4;
    const std::atomic<bool> *abort = nullptr;
};

struct DetectOutput {
    std::vector<std::pair<std::string, float>> probs; // renormalised over candidates
    bool aborted = false;
    bool failed = false;
    double ms = 0;
    int audio_ctx = 0;
};

// What a backend can do. decode.cpp / ingest.cpp branch on these, never on
// the backend type.
struct BackendCaps {
    bool language_select = false;     // decoding can be told the language
    bool language_detect = false;     // can score languages from audio (pre-pass, free LID)
    bool prompt = false;              // uses a text prompt (glossary, preceding text, committed text)
    bool logit_bias = false;          // vocabulary trie biasing inside the decoder
    bool beam = false;                // beam search / temperature fallback available
    bool elastic_context = false;     // benefits from the elastic (reduced) encoder context
    bool hallucination_prone = false; // writes fluent known lines ("Thank you.") on non-speech
    bool audio_context = false;       // decodes an utterance with audio of the previous one as left context
};

class BackendModel {
public:
    virtual ~BackendModel() = default;
    virtual bool multilingual() const = 0;
    virtual BackendCaps caps() const = 0;
    virtual const char *family() const = 0;                 // "whisper", "parakeet", "fake"
    // Can this model transcribe `code` (a whisper language code)?
    virtual bool supports_language(const std::string &code) const { return multilingual() || code == "en"; }
    virtual void fill_info(vocaret_model_info &info) const = 0;
    virtual uint64_t memory_bytes() const = 0;
    virtual void decode(const DecodeParams &params, DecodeOutput &out) = 0;
    virtual void detect_language(const DetectParams &params, DetectOutput &out) = 0;
    // Smallest encoder context the language pre-pass may use on this model
    // (large encoders lose language ID with very little context padding).
    virtual int lid_min_audio_ctx() const { return 0; }
    // Frees backend resources (engine destroy). decode() must not be running.
    virtual void release() = 0;
};

struct LoadOptions {
    int n_states = 1;            // pooled decode states (max_parallel_decodes)
    bool use_gpu = false;
    int gpu_device = 0;
    bool warmup = false;
    int n_threads = 4;
    const std::atomic<bool> *abort = nullptr; // async load cancellation
    std::atomic<uint64_t> *mem_counter = nullptr; // engine accounting for caches created later
};

// "fake:..." spec (see README). Throws vocaret::Error on bad syntax.
std::shared_ptr<BackendModel> load_fake_model(const std::string &spec);

// Throws vocaret::Error (MODEL_NOT_FOUND / MODEL_INVALID / UNSUPPORTED /
// SHUTDOWN when aborted).
std::shared_ptr<BackendModel> load_whisper_model(const std::string &path, const LoadOptions &opt);

// Estimated accounted bytes for a whisper model file before loading.
uint64_t estimate_whisper_model_bytes(uint64_t file_bytes, int n_states);

// Which loader a model file needs, from its header (never its name).
enum class ModelFamily { Unknown, Whisper, Parakeet };
ModelFamily sniff_model_family(const std::string &path);

// Throws vocaret::Error like load_whisper_model.
std::shared_ptr<BackendModel> load_parakeet_model(const std::string &path, const LoadOptions &opt);
uint64_t estimate_parakeet_model_bytes(uint64_t file_bytes, int n_states);

// Vocabulary biasing, both decoders: the boost for the first token of any
// term, relative to vocabulary_boost (VOCARET_VOCAB_START_RATIO overrides it
// for experiments).
inline float vocab_start_boost_ratio() {
    static const float r = [] {
        const char *e = std::getenv("VOCARET_VOCAB_START_RATIO");
        return e ? static_cast<float>(std::atof(e)) : 0.35f;
    }();
    return r;
}

bool whisper_backend_available();
const char *whisper_backend_system_info();
void debug_set_elastic(int enabled, int min_ctx, int margin);

} // namespace vocaret
