// WhisperBackend: one whisper_context per model (weights only, created with
// *_no_state) and a pool of whisper_state objects, one per decode worker.
// Sessions own no backend state; that is what bounds memory.
#include "backend.h"

#include "common.h"
#include "debug.h"
#include "log.h"
#include "sysinfo.h"
#include "text.h"

#include <atomic>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>

#if PARLANCE_HAVE_WHISPER
#include "whisper.h"
#endif

namespace parlance {

#if PARLANCE_HAVE_WHISPER

namespace {

// ------------------------------------------------------------ tunables -----

// Elastic encoder context: audio_ctx = ceil(window / 20 ms) + margin,
// clamped to [floor, n_audio_ctx]. One audio_ctx position = 2 mel frames =
// 20 ms. See README "Elastic audio context" for the measurements behind these.
constexpr int kElasticMarginCtx = 64;  // 1.28 s of encoder context after the audio
constexpr int kElasticMinCtx = 256;    // never encode less than 5.12 s
constexpr int kElasticRound = 32;      // round up so the graph shapes repeat

// Prompt budget in tokens (whisper keeps at most n_text_ctx/2 = 224).
constexpr int kPromptBudget = 200;
constexpr int kPromptCommittedMax = 120;
constexpr int kPromptVocabMax = 64;

// Trie biasing: a boost for tokens that continue a partially matched term,
// and a smaller one for the first token of any term.
constexpr float kStartBoostRatio = 0.35f;
constexpr int kMaxTermTokens = 24;

// Diagnostic overrides (read once): PARLANCE_ELASTIC_CTX=0 disables the
// elastic context, PARLANCE_ELASTIC_MIN / PARLANCE_ELASTIC_MARGIN override the
// floor and margin (in audio_ctx positions). Used for the measurements in the
// README; not part of the API.
struct ElasticTuning {
    std::atomic<bool> enabled{true};
    std::atomic<int> min_ctx{kElasticMinCtx};
    std::atomic<int> margin{kElasticMarginCtx};
};
ElasticTuning &elastic_tuning() {
    static ElasticTuning t;
    static std::once_flag once;
    std::call_once(once, [] {
        if (const char *e = std::getenv("PARLANCE_ELASTIC_CTX")) t.enabled = std::atoi(e) != 0;
        if (const char *e = std::getenv("PARLANCE_ELASTIC_MIN")) t.min_ctx = std::max(32, std::atoi(e));
        if (const char *e = std::getenv("PARLANCE_ELASTIC_MARGIN")) t.margin = std::max(0, std::atoi(e));
    });
    return t;
}

int elastic_audio_ctx(size_t n_samples, int n_audio_ctx) {
    const ElasticTuning &t = elastic_tuning();
    if (!t.enabled.load()) return 0;
    int ctx = static_cast<int>((n_samples + 319) / 320) + t.margin.load();
    ctx = (ctx + kElasticRound - 1) / kElasticRound * kElasticRound;
    ctx = std::max(ctx, t.min_ctx.load());
    if (ctx >= n_audio_ctx) return 0; // full context
    return ctx;
}

// --------------------------------------------------------------- trie ------

// Vocabulary biasing data for one (terms, boost) pair: the glossary prompt
// tokens and the token trie. Shared by every session using the same terms.
struct BiasData {
    std::string key;                              // canonical terms + boost (cache key)
    std::vector<whisper_token> vocab_prompt;      // glossary tokens
    size_t bytes = 0;                             // accounted size
    struct Node {
        std::vector<std::pair<whisper_token, int>> next; // sorted by token
    };
    std::vector<Node> nodes; // nodes[0] = root
    int max_depth = 0;
    float boost = 0;
    float start_boost = 0;
    whisper_token eot = 0;
    bool has_trie() const { return boost > 0 && nodes.size() > 1; }

    int child(int node, whisper_token t) const {
        const auto &v = nodes[static_cast<size_t>(node)].next;
        auto it = std::lower_bound(v.begin(), v.end(), t,
                                   [](const std::pair<whisper_token, int> &a, whisper_token b) { return a.first < b; });
        if (it == v.end() || it->first != t) return -1;
        return it->second;
    }
    void insert(const std::vector<whisper_token> &seq) {
        int node = 0;
        for (whisper_token t : seq) {
            int c = child(node, t);
            if (c < 0) {
                c = static_cast<int>(nodes.size());
                nodes.emplace_back();
                auto &v = nodes[static_cast<size_t>(node)].next;
                auto it = std::lower_bound(
                    v.begin(), v.end(), t,
                    [](const std::pair<whisper_token, int> &a, whisper_token b) { return a.first < b; });
                v.insert(it, {t, c});
            }
            node = c;
        }
        max_depth = std::max(max_depth, static_cast<int>(seq.size()));
    }
};

// Stateless: everything is derived from the token history whisper passes in,
// so it is safe when beam search calls it from several threads at once.
void bias_logits_filter(whisper_context * /*ctx*/, whisper_state * /*state*/, const whisper_token_data *tokens,
                        int n_tokens, float *logits, void *user) {
    const BiasData *b = static_cast<const BiasData *>(user);
    if (!b || !b->has_trie()) return;
    // Most recent text tokens (timestamps and specials are transparent).
    whisper_token hist[kMaxTermTokens];
    int h = 0;
    for (int i = n_tokens - 1; i >= 0 && h < b->max_depth && h < kMaxTermTokens; --i) {
        if (tokens[i].id >= b->eot) continue;
        hist[h++] = tokens[i].id;
    }
    whisper_token boosted[64];
    int nb = 0;
    auto boost_once = [&](whisper_token t, float v) {
        for (int k = 0; k < nb; ++k)
            if (boosted[k] == t) return;
        if (nb < 64) boosted[nb++] = t;
        logits[t] += v;
    };
    // Continuations of every suffix of the history that is a trie path.
    for (int len = std::min(h, b->max_depth); len >= 1; --len) {
        int node = 0;
        for (int k = len - 1; k >= 0 && node >= 0; --k) node = b->child(node, hist[k]);
        if (node <= 0) continue;
        for (const auto &e : b->nodes[static_cast<size_t>(node)].next) boost_once(e.first, b->boost);
    }
    if (b->start_boost > 0)
        for (const auto &e : b->nodes[0].next) boost_once(e.first, b->start_boost);
}

std::vector<whisper_token> tokenize(whisper_context *ctx, const std::string &text) {
    std::vector<whisper_token> toks;
    if (text.empty()) return toks;
    toks.resize(std::max<size_t>(64, text.size() + 16));
    int n = whisper_tokenize(ctx, text.c_str(), toks.data(), static_cast<int>(toks.size()));
    if (n < 0) {
        toks.resize(static_cast<size_t>(-n));
        n = whisper_tokenize(ctx, text.c_str(), toks.data(), static_cast<int>(toks.size()));
    }
    toks.resize(static_cast<size_t>(std::max(n, 0)));
    return toks;
}

std::string ascii_lower(std::string s) {
    for (auto &c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
std::string ascii_capitalize(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 32);
    return s;
}

// Start-of-term boost relative to vocabulary_boost (PARLANCE_VOCAB_START_RATIO
// overrides it for experiments).
float start_boost_ratio() {
    static const float r = [] {
        const char *e = std::getenv("PARLANCE_VOCAB_START_RATIO");
        return e ? static_cast<float>(std::atof(e)) : kStartBoostRatio;
    }();
    return r;
}

// Spellings a term may be decoded in: as given, lower-case, capitalised;
// each with and without the leading space whisper puts before words. A
// multi-word term ("Pull Request") also gets its hyphenated compound form
// ("Pull-Request", how German writes English compounds).
std::vector<std::string> surface_forms(const std::string &term) {
    std::vector<std::string> forms;
    auto add = [&](const std::string &f) {
        if (std::find(forms.begin(), forms.end(), f) == forms.end()) forms.push_back(f);
    };
    std::vector<std::string> bases{term};
    if (term.find(' ') != std::string::npos) {
        std::string hy = term;
        std::replace(hy.begin(), hy.end(), ' ', '-');
        bases.push_back(hy);
    }
    for (const std::string &b : bases) {
        for (const std::string &v : {b, ascii_lower(b), ascii_capitalize(b)}) {
            add(v);
            add(" " + v);
        }
    }
    return forms;
}

// ---------------------------------------------------------- file loader ----

struct FileReader {
    std::FILE *f = nullptr;
    const std::atomic<bool> *abort = nullptr;
    uint64_t read_bytes = 0;
    bool aborted = false;
    bool truncated = false; // the file ended in the middle of a record
};

size_t file_read(void *ctx, void *out, size_t n) {
    auto *r = static_cast<FileReader *>(ctx);
    // Large tensors are read in 4 MiB pieces with an abort check between
    // them. An abort is only honoured once past the header/vocabulary (the
    // first 4 MiB) so whisper never sees a half-read header; afterwards the
    // rest is zero-filled and EOF reported, which makes the tensor loop stop
    // at the next tensor header.
    constexpr size_t kPiece = size_t(4) << 20;
    uint8_t *dst = static_cast<uint8_t *>(out);
    size_t done = 0;
    while (done < n) {
        if (!r->aborted && r->abort && r->read_bytes > kPiece && r->abort->load(std::memory_order_relaxed))
            r->aborted = true;
        if (r->aborted) break;
        const size_t want = std::min(kPiece, n - done);
        const size_t got = std::fread(dst + done, 1, want, r->f);
        done += got;
        r->read_bytes += got;
        if (got < want) {
            // End of file inside a read. The loader's own end-of-file probe is
            // a few 4-byte reads at a record boundary that get nothing; a read
            // that got only part of its bytes, or a large one that got none,
            // means the file stops mid-record (an interrupted download). The
            // loader ignores the short count and would run on zeroed weights.
            if (done > 0 || n > 16) r->truncated = true;
            break;
        }
    }
    if (done < n) std::memset(dst + done, 0, n - done);
    return r->aborted ? n : done;
}
bool file_eof(void *ctx) {
    auto *r = static_cast<FileReader *>(ctx);
    return r->aborted || std::feof(r->f) != 0;
}
void file_close(void *) {}

bool abort_cb(void *user) {
    auto *a = static_cast<const std::atomic<bool> *>(user);
    const bool abort = a && a->load(std::memory_order_relaxed);
    // whisper logs "failed to encode/decode" at ERROR when we abort it; that
    // is expected, so demote backend errors on this thread for the rest of
    // the call (decode() clears the flag afterwards).
    if (abort) set_backend_quiet(true);
    return abort;
}

// Counts encoder passes of one whisper_full call: when whisper seeks past a
// first 30 s chunk (or the decoder stopped early and it re-encodes the rest)
// the state no longer holds the encoder output of the whole window.
struct EncoderCount {
    const std::atomic<bool> *abort;
    int passes = 0;
};
bool encoder_begin_counting_cb(whisper_context *, whisper_state *, void *user) {
    auto *c = static_cast<EncoderCount *>(user);
    c->passes++;
    return !abort_cb(const_cast<std::atomic<bool> *>(c->abort));
}

// --------------------------------------------------------------- model -----

class WhisperModel : public BackendModel {
public:
    WhisperModel() { live_counters().models++; }
    ~WhisperModel() override {
        release();
        live_counters().models--;
    }

    bool load(const std::string &path, const LoadOptions &opt) {
        path_ = path;
        const int64_t size = file_size_utf8(path);
        if (size < 0) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "cannot open model file '" + path + "'");
        file_bytes_ = static_cast<uint64_t>(size);
        FileReader reader;
        reader.f = fopen_utf8(path, "rb");
        if (!reader.f) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "cannot open model file '" + path + "'");
        uint32_t magic = 0;
        if (std::fread(&magic, 1, 4, reader.f) != 4 || magic != 0x67676d6cu) {
            std::fclose(reader.f);
            fail(PARLANCE_ERR_MODEL_INVALID, "'" + path + "' is not a ggml whisper model");
        }
        std::fseek(reader.f, 0, SEEK_SET);
        reader.abort = opt.abort;

        whisper_context_params cp = whisper_context_default_params();
        cp.use_gpu = opt.use_gpu;
        cp.gpu_device = opt.gpu_device;
        cp.flash_attn = true;
        cp.dtw_token_timestamps = false;

        whisper_model_loader loader;
        loader.context = &reader;
        loader.read = file_read;
        loader.eof = file_eof;
        loader.close = file_close;

        MemCapture cap;
        {
            ScopedMemCapture sc(&cap);
            ctx_ = whisper_init_with_params_no_state(&loader, cp);
        }
        std::fclose(reader.f);
        if (reader.aborted) {
            if (ctx_) whisper_free(ctx_);
            ctx_ = nullptr;
            fail(PARLANCE_ERR_SHUTDOWN, "model load aborted");
        }
        if (reader.truncated) {
            if (ctx_) whisper_free(ctx_);
            ctx_ = nullptr;
            fail(PARLANCE_ERR_MODEL_INVALID,
                 "'" + path + "' is incomplete: the file ends in the middle of the model data (download or copy it again)");
        }
        if (!ctx_) fail(PARLANCE_ERR_MODEL_INVALID, "whisper could not load '" + path + "'");
        weights_bytes_ = std::max<uint64_t>(file_bytes_, static_cast<uint64_t>(cap.model_mb * 1e6));

        for (int i = 0; i < std::max(1, opt.n_states); ++i) {
            MemCapture sc_cap;
            whisper_state *st;
            {
                ScopedMemCapture sc(&sc_cap);
                st = whisper_init_state(ctx_);
            }
            if (!st) fail(PARLANCE_ERR_OUT_OF_MEMORY, "whisper_init_state failed");
            states_.push_back(st);
            free_.push_back(st);
            uint64_t bytes = static_cast<uint64_t>((sc_cap.kv_mb + sc_cap.compute_mb) * 1e6);
            if (sc_cap.lines == 0) bytes = estimate_state_bytes();
            state_bytes_ += bytes;
        }
        multilingual_ = whisper_is_multilingual(ctx_) != 0;
        eot_ = whisper_token_eot(ctx_);
        n_audio_ctx_ = whisper_n_audio_ctx(ctx_);
        n_audio_layer_ = whisper_model_n_audio_layer(ctx_);
        n_threads_ = opt.n_threads;
        mem_counter_ = opt.mem_counter;
        if (opt.warmup) warmup();
        return true;
    }

    bool multilingual() const override { return multilingual_; }
    BackendCaps caps() const override {
        BackendCaps c;
        c.language_select = multilingual_;
        c.language_detect = multilingual_;
        c.prompt = true;
        c.logit_bias = true;
        c.beam = true;
        c.elastic_context = true;
        c.hallucination_prone = true;
        return c;
    }
    const char *family() const override { return "whisper"; }

    // Measured (README "Language pre-pass"): on 3 s slices tiny/base/small
    // decide as well at 160 positions as at 256, large-v3-turbo errs 3x as
    // often at 160 as at 256.
    int lid_min_audio_ctx() const override { return n_audio_layer_ >= 24 ? 256 : 0; }

    void fill_info(parlance_model_info &info) const override {
        info.multilingual = multilingual_ ? 1 : 0;
        info.file_bytes = file_bytes_;
        info.memory_bytes = memory_bytes();
        if (ctx_) {
            info.audio_layers = static_cast<uint32_t>(whisper_model_n_audio_layer(ctx_));
            info.text_layers = static_cast<uint32_t>(whisper_model_n_text_layer(ctx_));
            info.vocab_size = static_cast<uint32_t>(whisper_model_n_vocab(ctx_));
            std::snprintf(info.type, sizeof(info.type), "%s", model_type_name().c_str());
        }
    }

    uint64_t memory_bytes() const override { return weights_bytes_ + state_bytes_; }

    void decode(const DecodeParams &p, DecodeOutput &out) override {
        const double t0 = now_ms();
        whisper_state *st = acquire(p.abort);
        if (!st) {
            out.aborted = true;
            out.decode_ms = now_ms() - t0;
            return;
        }
        struct Releaser {
            WhisperModel *m;
            whisper_state *s;
            ~Releaser() { m->release_state(s); }
        } rel{this, st};

        std::shared_ptr<const BiasData> bias = get_bias(p.context);
        std::shared_ptr<const std::vector<whisper_token>> preceding = get_preceding(p.context);
        std::vector<whisper_token> prompt = build_prompt(bias.get(), preceding.get(), p.committed_text);

        whisper_full_params wp =
            whisper_full_default_params(p.beam ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY);
        wp.n_threads = std::max(1, p.n_threads);
        wp.no_context = true; // pooled states: never inherit another session's text
        wp.no_timestamps = false;
        wp.single_segment = false;
        wp.print_special = false;
        wp.print_progress = false;
        wp.print_realtime = false;
        wp.print_timestamps = false;
        wp.token_timestamps = p.token_timestamps;
        wp.language = p.language.empty() ? "en" : p.language.c_str();
        wp.detect_language = false;
        wp.suppress_blank = true;
        wp.suppress_nst = true;
        wp.temperature = 0.0f;
        wp.temperature_inc = p.temperature_fallback ? 0.2f : 0.0f;
        wp.beam_search.beam_size = p.beam_size;
        wp.greedy.best_of = 5;
        wp.audio_ctx = p.elastic_audio_ctx ? elastic_audio_ctx(p.n_samples, n_audio_ctx_) : 0;
        wp.prompt_tokens = prompt.empty() ? nullptr : prompt.data();
        wp.prompt_n_tokens = static_cast<int>(prompt.size());
        wp.carry_initial_prompt = false;
        static const std::atomic<bool> never{false};
        void *abort_user = const_cast<std::atomic<bool> *>(p.abort ? p.abort : &never);
        wp.abort_callback = abort_cb;
        wp.abort_callback_user_data = abort_user;
        EncoderCount enc{static_cast<const std::atomic<bool> *>(abort_user)};
        wp.encoder_begin_callback = encoder_begin_counting_cb;
        wp.encoder_begin_callback_user_data = &enc;
        if (bias && bias->has_trie()) {
            wp.logits_filter_callback = bias_logits_filter;
            wp.logits_filter_callback_user_data = const_cast<BiasData *>(bias.get());
        }
        out.audio_ctx = wp.audio_ctx;

        const int rc = whisper_full_with_state(ctx_, st, wp, p.samples, static_cast<int>(p.n_samples));
        const bool aborted = abort_cb(abort_user);
        set_backend_quiet(false);
        if (aborted) {
            out.aborted = true;
            out.decode_ms = now_ms() - t0;
            return;
        }
        if (rc != 0) {
            out.failed = true;
            out.error = "whisper_full_with_state returned " + std::to_string(rc);
            out.decode_ms = now_ms() - t0;
            return;
        }
        const int n_seg = whisper_full_n_segments_from_state(st);
        for (int i = 0; i < n_seg; ++i) {
            SegmentOut seg;
            seg.t0_ms = static_cast<int32_t>(whisper_full_get_segment_t0_from_state(st, i) * 10);
            seg.t1_ms = static_cast<int32_t>(whisper_full_get_segment_t1_from_state(st, i) * 10);
            seg.no_speech_prob = whisper_full_get_segment_no_speech_prob_from_state(st, i);
            const int n_tok = whisper_full_n_tokens_from_state(st, i);
            for (int j = 0; j < n_tok; ++j) {
                const whisper_token id = whisper_full_get_token_id_from_state(st, i, j);
                if (id >= eot_) continue; // timestamps and specials
                whisper_token_data d = whisper_full_get_token_data_from_state(st, i, j);
                TokenOut t;
                const char *s = whisper_token_to_str(ctx_, id);
                t.text = s ? s : "";
                t.p = d.p;
                t.plog = d.plog;
                if (p.token_timestamps) {
                    // whisper reports an unknown time as -1 (centiseconds).
                    t.t0_ms = d.t0 >= 0 ? static_cast<int32_t>(d.t0 * 10) : -1;
                    t.t1_ms = d.t1 >= 0 ? static_cast<int32_t>(d.t1 * 10) : -1;
                }
                seg.tokens.push_back(std::move(t));
            }
            out.segments.push_back(std::move(seg));
        }
        // The free language estimate needs the encoder output of the whole
        // window, i.e. exactly one encoder pass.
        if (!p.detect_candidates.empty() && multilingual_ && p.n_samples >= kSampleRate / 2 && enc.passes == 1) {
            score_language(st, p, out);
        }
        out.encoder_passes = enc.passes;
        out.decode_ms = now_ms() - t0;
    }

    // Encoder-only language ID: run whisper_full_with_state on the slice and
    // stop it right after the encoder (whisper consults abort_callback only
    // after an encoder pass and after decoder steps), then score the language
    // tokens with one decoder step on <|startoftranscript|>.
    void detect_language(const DetectParams &p, DetectOutput &out) override {
        const double t0 = now_ms();
        whisper_state *st = acquire(p.abort);
        if (!st) {
            out.aborted = true;
            out.ms = now_ms() - t0;
            return;
        }
        struct Releaser {
            WhisperModel *m;
            whisper_state *s;
            ~Releaser() { m->release_state(s); }
        } rel{this, st};
        if (!multilingual_ || p.candidates.empty() || p.n_samples < size_t(kSampleRate) / 4) {
            out.failed = true;
            out.ms = now_ms() - t0;
            return;
        }
        whisper_full_params wp = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        wp.n_threads = std::max(1, p.n_threads);
        wp.no_context = true;
        wp.no_timestamps = true;
        wp.single_segment = true;
        wp.print_special = wp.print_progress = wp.print_realtime = wp.print_timestamps = false;
        wp.language = p.candidates.front().c_str(); // any fixed language: no auto-detect inside whisper
        wp.detect_language = false;
        wp.temperature_inc = 0.0f;
        int ctx = p.audio_ctx <= 0 ? 0 : std::min(p.audio_ctx, n_audio_ctx_);
        if (ctx >= n_audio_ctx_) ctx = 0;
        wp.audio_ctx = ctx;
        struct Stop {
            const std::atomic<bool> *user;
        } stop{p.abort};
        wp.encoder_begin_callback = [](whisper_context *, whisper_state *, void *u) {
            const auto *s = static_cast<Stop *>(u);
            return !(s->user && s->user->load());
        };
        wp.encoder_begin_callback_user_data = &stop;
        wp.abort_callback = [](void *) {
            set_backend_quiet(true); // the "failed to encode" that follows is ours
            return true;
        };
        wp.abort_callback_user_data = &stop;
        (void)whisper_full_with_state(ctx_, st, wp, p.samples, static_cast<int>(p.n_samples));
        set_backend_quiet(false);
        out.audio_ctx = ctx;
        if (p.abort && p.abort->load()) {
            out.aborted = true;
            out.ms = now_ms() - t0;
            return;
        }
        DecodeParams dp;
        dp.detect_candidates = p.candidates;
        dp.n_threads = p.n_threads;
        DecodeOutput tmp;
        score_language(st, dp, tmp);
        out.probs = std::move(tmp.lang_probs);
        out.failed = out.probs.empty();
        out.ms = now_ms() - t0;
    }

    void release() override {
        std::lock_guard<std::mutex> lk(pool_m_);
        for (whisper_state *s : states_) whisper_free_state(s);
        states_.clear();
        free_.clear();
        if (ctx_) whisper_free(ctx_);
        ctx_ = nullptr;
        released_ = true;
        pool_cv_.notify_all();
        {
            std::lock_guard<std::mutex> bl(bias_m_);
            for (auto &e : vocab_cache_.items) account(-static_cast<int64_t>(e.second->bytes));
            for (auto &e : preceding_cache_.items)
                account(-static_cast<int64_t>(e.second->size() * sizeof(whisper_token) + e.first.size()));
            vocab_cache_.items.clear();
            preceding_cache_.items.clear();
        }
    }

private:
    // The window was just encoded by whisper_full_with_state; one decoder
    // step on <|startoftranscript|> scores the language tokens against that
    // same encoder output: no second encoder pass.
    void score_language(whisper_state *st, const DecodeParams &p, DecodeOutput &out) {
        const whisper_token sot = whisper_token_sot(ctx_);
        if (whisper_decode_with_state(ctx_, st, &sot, 1, 0, std::max(1, p.n_threads)) != 0) return;
        const float *logits = whisper_get_logits_from_state(st);
        if (!logits) return;
        std::vector<std::pair<std::string, float>> scores;
        float mx = -INFINITY;
        for (const auto &code : p.detect_candidates) {
            const int id = whisper_lang_id(code.c_str());
            if (id < 0) continue;
            const float l = logits[whisper_token_lang(ctx_, id)];
            scores.emplace_back(code, l);
            mx = std::max(mx, l);
        }
        double sum = 0;
        for (auto &s : scores) {
            s.second = std::exp(s.second - mx);
            sum += s.second;
        }
        if (sum <= 0) return;
        for (auto &s : scores) s.second = static_cast<float>(s.second / sum);
        out.lang_probs = std::move(scores);
    }

    std::vector<whisper_token> build_prompt(const BiasData *bias, const std::vector<whisper_token> *preceding,
                                            const std::string &committed) {
        std::vector<whisper_token> committed_tok;
        if (!committed.empty()) {
            committed_tok = tokenize(ctx_, " " + committed);
            if (static_cast<int>(committed_tok.size()) > kPromptCommittedMax)
                committed_tok.erase(committed_tok.begin(), committed_tok.end() - kPromptCommittedMax);
        }
        int budget = kPromptBudget - static_cast<int>(committed_tok.size());
        std::vector<whisper_token> prompt;
        if (bias) {
            const int nv = std::min<int>(static_cast<int>(bias->vocab_prompt.size()), std::max(0, budget));
            prompt.insert(prompt.end(), bias->vocab_prompt.begin(), bias->vocab_prompt.begin() + nv);
            budget -= nv;
        }
        if (preceding) {
            const int np = std::min<int>(static_cast<int>(preceding->size()), std::max(0, budget));
            prompt.insert(prompt.end(), preceding->end() - np, preceding->end());
        }
        prompt.insert(prompt.end(), committed_tok.begin(), committed_tok.end());
        return prompt;
    }

    // Small LRU caches. The vocabulary trie is keyed by its content (terms +
    // boost), not by context snapshot, so hosts that call set_context per
    // keystroke (only preceding_text changing) never re-tokenise the
    // vocabulary; preceding_text is tokenised on its own. Cached bytes are
    // added to the engine's accounted memory.
    template <typename V>
    struct Lru {
        std::deque<std::pair<std::string, std::shared_ptr<const V>>> items;
        std::shared_ptr<const V> find(const std::string &k) {
            for (auto it = items.begin(); it != items.end(); ++it) {
                if (it->first == k) {
                    auto v = it->second;
                    items.erase(it);
                    items.emplace_back(k, v);
                    return v;
                }
            }
            return nullptr;
        }
    };
    static constexpr size_t kCacheEntries = 8;

    void account(int64_t delta) {
        if (!mem_counter_ || delta == 0) return;
        if (delta > 0) mem_counter_->fetch_add(static_cast<uint64_t>(delta));
        else mem_counter_->fetch_sub(static_cast<uint64_t>(-delta));
    }

    std::shared_ptr<const BiasData> get_bias(const std::shared_ptr<const ContextSnapshot> &c) {
        if (!c || c->vocab.empty()) return nullptr;
        std::string key;
        for (const auto &t : c->vocab) {
            key += t;
            key += '\x1f';
        }
        key += std::to_string(c->boost);
        {
            std::lock_guard<std::mutex> lk(bias_m_);
            if (auto hit = vocab_cache_.find(key)) return hit;
        }
        auto b = build_vocab_bias(c->vocab, c->boost);
        b->key = key;
        std::lock_guard<std::mutex> lk(bias_m_);
        if (auto hit = vocab_cache_.find(key)) return hit; // built concurrently
        account(static_cast<int64_t>(b->bytes));
        vocab_cache_.items.emplace_back(key, b);
        while (vocab_cache_.items.size() > kCacheEntries) {
            account(-static_cast<int64_t>(vocab_cache_.items.front().second->bytes));
            vocab_cache_.items.pop_front();
        }
        return b;
    }

    std::shared_ptr<const std::vector<whisper_token>> get_preceding(const std::shared_ptr<const ContextSnapshot> &c) {
        if (!c || c->preceding_tail.empty()) return nullptr;
        {
            std::lock_guard<std::mutex> lk(bias_m_);
            if (auto hit = preceding_cache_.find(c->preceding_tail)) return hit;
        }
        auto toks = std::make_shared<const std::vector<whisper_token>>(tokenize(ctx_, " " + c->preceding_tail));
        std::lock_guard<std::mutex> lk(bias_m_);
        account(static_cast<int64_t>(toks->size() * sizeof(whisper_token) + c->preceding_tail.size()));
        preceding_cache_.items.emplace_back(c->preceding_tail, toks);
        while (preceding_cache_.items.size() > kCacheEntries) {
            const auto &f = preceding_cache_.items.front();
            account(-static_cast<int64_t>(f.second->size() * sizeof(whisper_token) + f.first.size()));
            preceding_cache_.items.pop_front();
        }
        return toks;
    }

    std::shared_ptr<BiasData> build_vocab_bias(const std::vector<std::string> &vocab, float boost) {
        auto b = std::make_shared<BiasData>();
        b->eot = eot_;
        b->nodes.emplace_back();
        std::string glossary;
        for (const auto &t : vocab) {
            if (!glossary.empty()) glossary += ", ";
            glossary += t;
        }
        b->vocab_prompt = tokenize(ctx_, " " + glossary + ".");
        if (static_cast<int>(b->vocab_prompt.size()) > kPromptVocabMax) b->vocab_prompt.resize(kPromptVocabMax);
        if (boost > 0) {
            b->boost = boost;
            b->start_boost = boost * start_boost_ratio();
            for (const auto &term : vocab) {
                for (const auto &f : surface_forms(term)) {
                    auto seq = tokenize(ctx_, f);
                    if (seq.empty() || static_cast<int>(seq.size()) > kMaxTermTokens) continue;
                    b->insert(seq);
                }
            }
        }
        size_t bytes = sizeof(BiasData) + b->vocab_prompt.size() * sizeof(whisper_token);
        for (const auto &n : b->nodes) bytes += sizeof(n) + n.next.size() * sizeof(n.next[0]);
        b->bytes = bytes;
        return b;
    }

    whisper_state *acquire(const std::atomic<bool> *abort) {
        std::unique_lock<std::mutex> lk(pool_m_);
        // Workers never hold more than one state of a model at a time and there
        // are as many states as workers, so this does not wait in practice;
        // still, observe abort and release() instead of waiting forever.
        while (free_.empty()) {
            if (released_ || (abort && abort->load())) return nullptr;
            pool_cv_.wait_for(lk, std::chrono::milliseconds(50));
        }
        whisper_state *s = free_.back();
        free_.pop_back();
        return s;
    }
    void release_state(whisper_state *s) {
        {
            std::lock_guard<std::mutex> lk(pool_m_);
            free_.push_back(s);
        }
        pool_cv_.notify_one();
    }

    void warmup() {
        std::vector<float> noise(kSampleRate, 0.0f);
        uint32_t seed = 12345;
        for (auto &v : noise) {
            seed = seed * 1664525u + 1013904223u;
            v = (static_cast<float>(seed >> 9) / float(1u << 23) - 0.5f) * 0.002f;
        }
        DecodeParams p;
        p.samples = noise.data();
        p.n_samples = noise.size();
        p.language = multilingual_ ? "en" : "";
        p.n_threads = n_threads_;
        DecodeOutput out;
        decode(p, out);
    }

    uint64_t estimate_state_bytes() const {
        // Fallback if whisper's size reports were not captured.
        const uint64_t ts = static_cast<uint64_t>(whisper_model_n_text_state(ctx_));
        const uint64_t tl = static_cast<uint64_t>(whisper_model_n_text_layer(ctx_));
        const uint64_t as = static_cast<uint64_t>(whisper_model_n_audio_state(ctx_));
        const uint64_t kv_self = 2 * tl * 512 * ts * 2 * 7;
        const uint64_t kv_cross = 2 * tl * 1536 * ts * 2;
        const uint64_t compute = 1500 * as * 4 * 24;
        return kv_self + kv_cross + compute;
    }

    std::string model_type_name() const {
        const int nl = whisper_model_n_audio_layer(ctx_);
        const int nv = whisper_model_n_vocab(ctx_);
        const int tl = whisper_model_n_text_layer(ctx_);
        std::string base;
        switch (nl) {
        case 4: base = "tiny"; break;
        case 6: base = "base"; break;
        case 12: base = "small"; break;
        case 24: base = "medium"; break;
        case 32: base = nv == 51866 ? (tl == 4 ? "large-v3-turbo" : "large-v3") : "large"; break;
        default: base = whisper_model_type_readable(ctx_); break;
        }
        if (!multilingual_) base += ".en";
        return base;
    }

    std::string path_;
    whisper_context *ctx_ = nullptr;
    std::vector<whisper_state *> states_;
    std::vector<whisper_state *> free_;
    std::mutex pool_m_;
    std::condition_variable pool_cv_;
    std::mutex bias_m_;
    Lru<BiasData> vocab_cache_;
    Lru<std::vector<whisper_token>> preceding_cache_;
    std::atomic<uint64_t> *mem_counter_ = nullptr;
    bool released_ = false; // pool_m_
    uint64_t file_bytes_ = 0;
    uint64_t weights_bytes_ = 0;
    uint64_t state_bytes_ = 0;
    bool multilingual_ = false;
    whisper_token eot_ = 0;
    int n_audio_ctx_ = 1500;
    int n_audio_layer_ = 0;
    int n_threads_ = 4;
};

} // namespace

std::shared_ptr<BackendModel> load_whisper_model(const std::string &path, const LoadOptions &opt) {
    install_backend_log_hook();
    auto m = std::make_shared<WhisperModel>();
    m->load(path, opt);
    return m;
}

uint64_t estimate_whisper_model_bytes(uint64_t file_bytes, int n_states) {
    // Pre-load estimate only (the exact figure, from whisper's own buffer
    // reports, replaces it once loaded). A decode state is kv caches (beam
    // worst case) + compute buffers, ~100 MB of which (the decoder buffer) is
    // nearly size-independent: base measures 206 MB/state, tiny ~170 MB.
    const uint64_t per_state = (110ull << 20) + file_bytes * 2 / 5;
    return file_bytes + per_state * static_cast<uint64_t>(std::max(1, n_states));
}

bool whisper_backend_available() { return true; }
const char *whisper_backend_system_info() {
    install_backend_log_hook();
    return whisper_print_system_info();
}

void debug_set_elastic(int enabled, int min_ctx, int margin) {
    ElasticTuning &t = elastic_tuning();
    if (enabled >= 0) t.enabled = enabled != 0;
    if (min_ctx >= 0) t.min_ctx = std::max(32, min_ctx);
    if (margin >= 0) t.margin = margin;
}

#else // !PARLANCE_HAVE_WHISPER

void debug_set_elastic(int, int, int) {}

std::shared_ptr<BackendModel> load_whisper_model(const std::string &path, const LoadOptions &) {
    if (file_size_utf8(path) < 0) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "cannot open model file '" + path + "'");
    fail(PARLANCE_ERR_UNSUPPORTED, "this build has no whisper.cpp backend (PARLANCE_WHISPER=OFF)");
}
uint64_t estimate_whisper_model_bytes(uint64_t file_bytes, int) { return file_bytes; }
bool whisper_backend_available() { return false; }
const char *whisper_backend_system_info() { return "whisper.cpp backend not built"; }

#endif

} // namespace parlance

extern "C" void parlance_debug_set_elastic(int enabled, int min_ctx, int margin) {
    parlance::debug_set_elastic(enabled, min_ctx, margin);
}
