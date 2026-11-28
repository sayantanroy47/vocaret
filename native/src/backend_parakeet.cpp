// ParakeetBackend: NVIDIA Parakeet TDT (token-and-duration transducer) through
// the Parakeet implementation of whisper.cpp v1.9.6, vendored with small hooks
// in third_party_src/parakeet (a logits filter for vocabulary biasing, a
// separate thread count for the per-token graphs, the abort callback handed
// to the encoder graph). One parakeet_context
// per model (weights only) and a pool of parakeet_state objects, one per
// decode worker, like the whisper backend.
//
// What it cannot do (BackendCaps): be told the language, identify the
// language from audio, take a prompt, beam search. The session layer
// estimates the language from the decoded text instead.
#include "backend.h"

#include "common.h"
#include "log.h"
#include "sysinfo.h"
#include "text.h"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>

#if PARLANCE_HAVE_PARAKEET
#include "parakeet.h"
#endif

namespace parlance {

// ------------------------------------------------------------- sniffing ----

ModelFamily sniff_model_family(const std::string &path) {
    std::FILE *f = fopen_utf8(path, "rb");
    if (!f) return ModelFamily::Unknown;
    uint32_t magic = 0;
    int32_t h[8] = {0};
    const bool ok = std::fread(&magic, 1, 4, f) == 4 && std::fread(h, sizeof(int32_t), 8, f) == 8;
    std::fclose(f);
    if (!ok || magic != 0x67676d6cu) return ModelFamily::Unknown; // "ggml"
    // whisper: n_vocab, n_audio_ctx, n_audio_state, n_audio_head, n_audio_layer,
    //          n_text_ctx (448), n_text_state, ...
    // parakeet: n_vocab, n_audio_ctx, n_audio_state, n_audio_head, n_audio_layer,
    //          n_mels, ftype, n_fft, ...
    if (h[5] == 448) return ModelFamily::Whisper;
    if (h[0] > 0 && h[0] < 51000 && (h[5] == 80 || h[5] == 128)) return ModelFamily::Parakeet;
    if (h[0] >= 51000) return ModelFamily::Whisper;
    return ModelFamily::Unknown;
}

#if PARLANCE_HAVE_PARAKEET

namespace {

// The 25 European languages of Parakeet TDT 0.6b v3 (whisper codes).
const char *const kV3Languages[] = {"bg", "hr", "cs", "da", "nl", "en", "et", "fi", "fr", "de", "el", "hu", "it",
                                    "lv", "lt", "mt", "pl", "pt", "ro", "sk", "sl", "es", "sv", "ru", "uk"};

const char *const kSpmSpace = "\xE2\x96\x81"; // U+2581, SentencePiece word start
constexpr int kBeamWidth = 2;      // TDT beam with a vocabulary (pass 7: 2 beat 1, 3 and 4 on the mixed set)
constexpr float kBeamMargin = 5.0f; // widen where a boosted token is this close to the best
constexpr float kBoostScale = 2.0f;               // vocabulary_boost -> joint-logit boost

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
    // 4 MiB pieces with an abort check between them, never before the first
    // 4 MiB (header, mel filters, vocabulary); afterwards zero-fill.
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
    if (abort) set_backend_quiet(true); // the "failed to encode/decode" that follows is ours
    return abort;
}
bool encoder_begin_cb(parakeet_context *, parakeet_state *, void *user) { return !abort_cb(user); }

// Threads for the per-token prediction/joint graphs (PARLANCE_PARAKEET_DECODE_THREADS
// overrides it for measurements). They are tiny: more threads mostly spin.
int decode_threads(int n_threads) {
    static const int v = [] {
        const char *e = std::getenv("PARLANCE_PARAKEET_DECODE_THREADS");
        return e ? std::max(0, std::atoi(e)) : -1;
    }();
    if (v > 0) return std::min(v, n_threads);
    if (v == 0) return n_threads;
    return std::min(n_threads, 2);
}

int beam_width() {
    static const int v = [] {
        const char *e = std::getenv("PARLANCE_PARAKEET_BEAM");
        return e ? std::max(1, std::min(8, std::atoi(e))) : kBeamWidth;
    }();
    return v;
}
float beam_margin() {
    static const float v = [] {
        const char *e = std::getenv("PARLANCE_BEAM_MARGIN");
        return e ? static_cast<float>(std::atof(e)) : kBeamMargin;
    }();
    return v;
}

// ------------------------------------------------------ vocabulary fusion ----
//
// Shallow fusion in the greedy TDT loop. The vocabulary terms are spelled as
// SentencePiece text ("▁Pull▁Request": word starts carry U+2581) in a few
// surface forms and stored in a byte trie. At every step the decoded text so
// far is matched, from each recent word start, against the trie; where it
// ends inside a term, every piece that continues the term gets +boost; at the
// trie root, pieces that start a term get +start_boost. Working on text, not
// on one tokenisation of each term, means any segmentation the model chooses
// stays on the path.
struct Fusion {
    std::string key;
    size_t bytes = 0;
    float boost = 0;
    float start_boost = 0;
    struct Node {
        std::vector<std::pair<unsigned char, int>> next; // sorted by byte
        std::vector<int32_t> pieces;                      // pieces that continue a term from here
        std::vector<int32_t> overflow;                    // pieces that finish a term and run on into more letters
        bool term_end = false;                            // a whole term ends here
    };
    std::vector<Node> nodes; // nodes[0] = root
    int child(int node, unsigned char c) const {
        const auto &v = nodes[static_cast<size_t>(node)].next;
        auto it = std::lower_bound(v.begin(), v.end(), c,
                                   [](const std::pair<unsigned char, int> &a, unsigned char b) { return a.first < b; });
        return (it == v.end() || it->first != c) ? -1 : it->second;
    }
    void insert(const std::string &s) {
        int node = 0;
        for (unsigned char c : s) {
            int n = child(node, c);
            if (n < 0) {
                n = static_cast<int>(nodes.size());
                nodes.emplace_back();
                auto &v = nodes[static_cast<size_t>(node)].next;
                auto it = std::lower_bound(
                    v.begin(), v.end(), c,
                    [](const std::pair<unsigned char, int> &a, unsigned char b) { return a.first < b; });
                v.insert(it, {c, n});
            }
            node = n;
        }
        nodes[static_cast<size_t>(node)].term_end = true;
    }
};

std::string ascii_lower(std::string s) {
    for (auto &c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
std::string ascii_capitalize(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 32);
    return s;
}
std::string spm_form(const std::string &text) {
    std::string out = kSpmSpace;
    for (char c : text) {
        if (c == ' ') out += kSpmSpace;
        else out += c;
    }
    return out;
}

struct FusionCall {
    const Fusion *fusion;
    const std::vector<std::string> *pieces;   // id -> piece text
    const std::vector<int32_t> *word_inner;   // pieces that continue a word (no U+2581, not punctuation)
    int n_vocab;
};

void fusion_filter(parakeet_context *, parakeet_state *, const parakeet_token *tokens, int n_tokens, float *logits,
                   int n_logits, void *user) {
    const auto *call = static_cast<const FusionCall *>(user);
    const Fusion &fu = *call->fusion;
    const auto &pieces = *call->pieces;
    const int n_vocab = std::min(call->n_vocab, n_logits - 1); // the blank is last
    // Text of the last few pieces.
    std::string tail;
    for (int i = std::max(0, n_tokens - 12); i < n_tokens; ++i) {
        const int id = tokens[i];
        if (id >= 0 && id < static_cast<int>(pieces.size())) tail += pieces[static_cast<size_t>(id)];
    }
    int32_t done[96];
    int nd = 0;
    auto boost = [&](int32_t id, float v) {
        if (id < 0 || id >= n_vocab) return;
        for (int k = 0; k < nd; ++k)
            if (done[k] == id) return;
        if (nd < 96) done[nd++] = id;
        logits[id] += v;
    };
    // Continuations: from every word start in the tail.
    const size_t sl = std::strlen(kSpmSpace);
    size_t p = tail.find(kSpmSpace);
    int ended = -1; // a node where a whole term was just completed
    while (p != std::string::npos) {
        int node = 0;
        for (size_t i = p; i < tail.size() && node >= 0; ++i) node = fu.child(node, static_cast<unsigned char>(tail[i]));
        if (node > 0) {
            const Fusion::Node &fn = fu.nodes[static_cast<size_t>(node)];
            // PARLANCE_VOCAB_DEPTH_SCALE (measurements): the boost grows with
            // how much of the term is already matched, up to (1 + scale) at
            // 12 bytes. 0 = flat, the default.
            static const float depth_scale = [] {
                const char *e = std::getenv("PARLANCE_VOCAB_DEPTH_SCALE");
                return e ? static_cast<float>(std::atof(e)) : 0.0f;
            }();
            const size_t matched = tail.size() - std::min(tail.size(), p + sl);
            const float depth = 1.0f + depth_scale * static_cast<float>(std::min<size_t>(matched, 12)) / 12.0f;
            for (int32_t id : fn.pieces) boost(id, fu.boost * depth);
            for (int32_t id : fn.overflow)
                if (id < n_vocab) logits[id] -= fu.boost; // "Dockerfil" + "er"
            if (fn.term_end) ended = node;
        }
        p = tail.find(kSpmSpace, p + sl);
    }
    // A completed term should end its word there ("Dockerfile", not
    // "Dockerfiler"): favour the blank and word starts over pieces that would
    // glue on to it, except the term's own continuations (boosted above).
    if (ended > 0) {
        logits[n_logits - 1] += fu.boost; // blank
        const auto &own = fu.nodes[static_cast<size_t>(ended)].pieces;
        for (int32_t id : *call->word_inner)
            if (id < n_vocab && !std::binary_search(own.begin(), own.end(), id)) logits[id] -= fu.boost;
    }
    if (fu.start_boost > 0)
        for (int32_t id : fu.nodes[0].pieces) boost(id, fu.start_boost);
}

// --------------------------------------------------------------- model -----

class ParakeetModel : public BackendModel {
public:
    ParakeetModel() { live_counters().models++; }
    ~ParakeetModel() override {
        release();
        live_counters().models--;
    }

    void load(const std::string &path, const LoadOptions &opt) {
        const int64_t size = file_size_utf8(path);
        if (size < 0) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "cannot open model file '" + path + "'");
        file_bytes_ = static_cast<uint64_t>(size);
        FileReader reader;
        reader.f = fopen_utf8(path, "rb");
        if (!reader.f) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "cannot open model file '" + path + "'");
        reader.abort = opt.abort;
        parakeet_context_params cp = parakeet_context_default_params();
        cp.use_gpu = opt.use_gpu;
        cp.gpu_device = opt.gpu_device;
        parakeet_model_loader loader;
        loader.context = &reader;
        loader.read = file_read;
        loader.eof = file_eof;
        loader.close = file_close;
        MemCapture cap;
        {
            ScopedMemCapture sc(&cap);
            ctx_ = parakeet_init_with_params_no_state(&loader, cp);
        }
        std::fclose(reader.f);
        if (reader.aborted) {
            if (ctx_) parakeet_free(ctx_);
            ctx_ = nullptr;
            fail(PARLANCE_ERR_SHUTDOWN, "model load aborted");
        }
        if (reader.truncated) {
            if (ctx_) parakeet_free(ctx_);
            ctx_ = nullptr;
            fail(PARLANCE_ERR_MODEL_INVALID,
                 "'" + path + "' is incomplete: the file ends in the middle of the model data (download or copy it again)");
        }
        if (!ctx_) fail(PARLANCE_ERR_MODEL_INVALID, "parakeet could not load '" + path + "'");
        weights_bytes_ = std::max<uint64_t>(file_bytes_, static_cast<uint64_t>(cap.model_mb * 1e6));
        for (int i = 0; i < std::max(1, opt.n_states); ++i) {
            MemCapture sc_cap;
            parakeet_state *st;
            {
                ScopedMemCapture sc(&sc_cap);
                st = parakeet_init_state(ctx_);
            }
            if (!st) fail(PARLANCE_ERR_OUT_OF_MEMORY, "parakeet_init_state failed");
            states_.push_back(st);
            free_.push_back(st);
            uint64_t bytes = static_cast<uint64_t>((sc_cap.kv_mb + sc_cap.compute_mb) * 1e6);
            if (sc_cap.lines == 0) bytes = 200ull << 20;
            state_bytes_ += bytes;
        }
        n_vocab_ = parakeet_model_n_vocab(ctx_);
        n_audio_layer_ = parakeet_model_n_audio_layer(ctx_);
        multilingual_ = n_vocab_ >= 4096; // v3 (8192 pieces, 25 languages); v2 is English-only (1024)
        pieces_.resize(static_cast<size_t>(n_vocab_));
        for (int i = 0; i < n_vocab_; ++i) {
            const char *s = parakeet_token_to_str(ctx_, i);
            pieces_[static_cast<size_t>(i)] = s ? s : "";
            const size_t len = pieces_[static_cast<size_t>(i)].size();
            const std::string &pc = pieces_[static_cast<size_t>(i)];
            if (len > 0 && pc[0] != '<' && pc != "[BLANK]") {
                piece_ids_.emplace(pc, i);
                max_piece_len_ = std::max(max_piece_len_, len);
                const bool word_start = pc.compare(0, std::strlen(kSpmSpace), kSpmSpace) == 0;
                const bool punct = len == 1 && std::strchr(".,!?;:'\"-()[]{}", pc[0]) != nullptr;
                if (!word_start && !punct) word_inner_.push_back(i);
                sorted_pieces_.emplace_back(pc, i);
            }
        }
        std::sort(sorted_pieces_.begin(), sorted_pieces_.end());
        n_threads_ = opt.n_threads;
        mem_counter_ = opt.mem_counter;
        if (opt.warmup) warmup();
    }

    bool multilingual() const override { return multilingual_; }
    BackendCaps caps() const override {
        BackendCaps c;
        c.logit_bias = true; // shallow fusion through the vendored logits hook
        c.audio_context = true; // exact token times: left context words are cut off cleanly
        return c;
    }
    const char *family() const override { return "parakeet"; }
    bool supports_language(const std::string &code) const override {
        if (!multilingual_) return code == "en";
        for (const char *l : kV3Languages)
            if (code == l) return true;
        return false;
    }

    void fill_info(parlance_model_info &info) const override {
        info.multilingual = multilingual_ ? 1 : 0;
        info.file_bytes = file_bytes_;
        info.memory_bytes = memory_bytes();
        info.audio_layers = static_cast<uint32_t>(n_audio_layer_);
        info.text_layers = 0;
        info.vocab_size = static_cast<uint32_t>(n_vocab_);
        std::snprintf(info.type, sizeof(info.type), "%s",
                      multilingual_ ? "parakeet-tdt-0.6b-v3" : "parakeet-tdt-0.6b-v2");
    }

    uint64_t memory_bytes() const override { return weights_bytes_ + state_bytes_; }

    void decode(const DecodeParams &p, DecodeOutput &out) override {
        const double t0 = now_ms();
        parakeet_state *st = acquire(p.abort);
        if (!st) {
            out.aborted = true;
            out.decode_ms = now_ms() - t0;
            return;
        }
        struct Releaser {
            ParakeetModel *m;
            parakeet_state *s;
            ~Releaser() { m->release_state(s); }
        } rel{this, st};

        std::shared_ptr<const Fusion> fusion = get_fusion(p.context);
        FusionCall call{fusion.get(), &pieces_, &word_inner_, n_vocab_};

        parakeet_full_params wp = parakeet_full_default_params(PARAKEET_SAMPLING_GREEDY);
        wp.n_threads = std::max(1, p.n_threads);
        wp.n_threads_decode = decode_threads(wp.n_threads);
        wp.no_context = true; // pooled states: every decode starts fresh
        wp.audio_ctx = 0;     // the exact length: no elastic context for this model
        static const std::atomic<bool> never{false};
        void *abort_user = const_cast<std::atomic<bool> *>(p.abort ? p.abort : &never);
        wp.abort_callback = abort_cb;
        wp.abort_callback_user_data = abort_user;
        wp.encoder_begin_callback = encoder_begin_cb;
        wp.encoder_begin_callback_user_data = abort_user;
        if (fusion && !fusion->nodes.empty() && fusion->boost > 0) {
            wp.logits_filter_callback = fusion_filter;
            // TDT beam around vocabulary terms (vendored decoder; greedy
            // otherwise). PARLANCE_PARAKEET_BEAM / PARLANCE_BEAM_MARGIN for
            // measurements.
            wp.beam_size = p.final_pass ? beam_width() : 1;
            wp.beam_margin = beam_margin();
            wp.logits_filter_callback_user_data = &call;
        }
        out.audio_ctx = 0;
        out.encoder_passes = 1;

        // PARLANCE_TIMINGS=1: where the time of each decode goes (stderr).
        static const bool timings = std::getenv("PARLANCE_TIMINGS") != nullptr;
        parakeet_state_times tm0 = {}, tm1 = {};
        if (timings) parakeet_state_get_times(st, &tm0);
        const int rc = parakeet_full_with_state(ctx_, st, wp, p.samples, static_cast<int>(p.n_samples));
        if (timings) {
            parakeet_state_get_times(st, &tm1);
            std::fprintf(stderr,
                         "parakeet: %.2f s audio, %d threads (%d decode): mel %.1f ms, encode %.1f ms, "
                         "joint %.1f ms in %d steps, predict %.1f ms in %d steps (build %.1f, alloc %.1f, compute %.1f), "
                         "sampling %.1f ms, total %.1f ms%s\n",
                         double(p.n_samples) / 16000.0, wp.n_threads, wp.n_threads_decode,
                         double(tm1.mel_us - tm0.mel_us) / 1000.0, double(tm1.encode_us - tm0.encode_us) / 1000.0,
                         double(tm1.decode_us - tm0.decode_us) / 1000.0, int(tm1.n_decode - tm0.n_decode),
                         double(tm1.predict_us - tm0.predict_us) / 1000.0, int(tm1.n_predict - tm0.n_predict),
                         double(tm1.predict_build_us - tm0.predict_build_us) / 1000.0,
                         double(tm1.predict_alloc_us - tm0.predict_alloc_us) / 1000.0,
                         double(tm1.predict_compute_us - tm0.predict_compute_us) / 1000.0,
                         double(tm1.sample_us - tm0.sample_us) / 1000.0, now_ms() - t0,
                         wp.beam_size > 1 ? " (beam)" : "");
        }
        const bool aborted = abort_cb(abort_user);
        set_backend_quiet(false);
        if (aborted) {
            out.aborted = true;
            out.decode_ms = now_ms() - t0;
            return;
        }
        if (rc != 0) {
            out.failed = true;
            out.error = "parakeet_full_with_state returned " + std::to_string(rc);
            out.decode_ms = now_ms() - t0;
            return;
        }
        const int n_seg = parakeet_full_n_segments_from_state(st);
        const int32_t win_ms = static_cast<int32_t>(p.n_samples / kSamplesPerMs);
        for (int i = 0; i < n_seg; ++i) {
            SegmentOut seg;
            seg.t0_ms = 0;
            seg.t1_ms = win_ms;
            seg.no_speech_prob = 0.0f;
            const int nt = parakeet_full_n_tokens_from_state(st, i);
            bool first = true;
            for (int k = 0; k < nt; ++k) {
                const parakeet_token_data d = parakeet_full_get_token_data_from_state(st, i, k);
                if (d.id < 0 || d.id >= n_vocab_) continue;
                const std::string &piece = pieces_[static_cast<size_t>(d.id)];
                if (piece.empty() || piece[0] == '<') continue;
                char buf[256];
                const int n = parakeet_token_to_text(piece.c_str(), first, buf, static_cast<int>(sizeof(buf)) - 1);
                if (n <= 0) continue;
                buf[std::min(n, static_cast<int>(sizeof(buf)) - 1)] = '\0';
                TokenOut t;
                t.text = buf;
                t.p = d.p;
                t.plog = d.plog;
                // TDT times are encoder frames x subsampling = 10 ms mel frames.
                t.t0_ms = d.t0 >= 0 ? static_cast<int32_t>(std::min<int64_t>(d.t0 * 10, win_ms)) : -1;
                t.t1_ms = d.t1 >= 0 ? static_cast<int32_t>(std::min<int64_t>(d.t1 * 10, win_ms)) : -1;
                seg.tokens.push_back(std::move(t));
                first = false;
            }
            if (!seg.tokens.empty()) out.segments.push_back(std::move(seg));
        }
        out.decode_ms = now_ms() - t0;
    }

    void detect_language(const DetectParams &, DetectOutput &out) override {
        out.failed = true; // no language identification in this model
    }

    void release() override {
        std::lock_guard<std::mutex> lk(pool_m_);
        for (parakeet_state *s : states_) parakeet_free_state(s);
        states_.clear();
        free_.clear();
        if (ctx_) parakeet_free(ctx_);
        ctx_ = nullptr;
        released_ = true;
        pool_cv_.notify_all();
        std::lock_guard<std::mutex> bl(bias_m_);
        for (auto &e : fusion_cache_) account(-static_cast<int64_t>(e.second->bytes));
        fusion_cache_.clear();
    }

private:
    parakeet_state *acquire(const std::atomic<bool> *abort) {
        std::unique_lock<std::mutex> lk(pool_m_);
        while (free_.empty()) {
            if (released_ || (abort && abort->load())) return nullptr;
            pool_cv_.wait_for(lk, std::chrono::milliseconds(50));
        }
        parakeet_state *s = free_.back();
        free_.pop_back();
        return s;
    }
    void release_state(parakeet_state *s) {
        {
            std::lock_guard<std::mutex> lk(pool_m_);
            free_.push_back(s);
        }
        pool_cv_.notify_one();
    }

    void account(int64_t delta) {
        if (!mem_counter_ || delta == 0) return;
        if (delta > 0) mem_counter_->fetch_add(static_cast<uint64_t>(delta));
        else mem_counter_->fetch_sub(static_cast<uint64_t>(-delta));
    }

    // Fusion data per (terms, boost), LRU of 8, accounted.
    std::shared_ptr<const Fusion> get_fusion(const std::shared_ptr<const ContextSnapshot> &c) {
        if (!c || c->vocab.empty() || c->boost <= 0) return nullptr;
        std::string key;
        for (const auto &t : c->vocab) {
            key += t;
            key += '\x1f';
        }
        key += std::to_string(c->boost);
        {
            std::lock_guard<std::mutex> lk(bias_m_);
            for (auto it = fusion_cache_.begin(); it != fusion_cache_.end(); ++it)
                if (it->first == key) {
                    auto v = it->second;
                    fusion_cache_.erase(it);
                    fusion_cache_.emplace_back(key, v);
                    return v;
                }
        }
        auto f = build_fusion(c->vocab, c->boost);
        f->key = key;
        std::lock_guard<std::mutex> lk(bias_m_);
        account(static_cast<int64_t>(f->bytes));
        fusion_cache_.emplace_back(key, f);
        while (fusion_cache_.size() > 8) {
            account(-static_cast<int64_t>(fusion_cache_.front().second->bytes));
            fusion_cache_.pop_front();
        }
        return f;
    }

    std::shared_ptr<Fusion> build_fusion(const std::vector<std::string> &vocab, float boost) const {
        auto f = std::make_shared<Fusion>();
        // The joint network needs about twice whisper's boost for the same effect
        // (bench/data/mixed: whisper's default 2.0 corresponds to 4 here), so
        // vocabulary_boost keeps one meaning across backends.
        f->boost = boost * kBoostScale;
        f->start_boost = boost * start_ratio();
        f->nodes.emplace_back();
        std::vector<std::string> forms;
        auto add = [&](const std::string &s) {
            const std::string form = spm_form(s);
            if (std::find(forms.begin(), forms.end(), form) == forms.end()) forms.push_back(form);
        };
        for (const auto &term : vocab) {
            std::vector<std::string> bases{term};
            if (term.find(' ') != std::string::npos) {
                std::string hy = term;
                std::replace(hy.begin(), hy.end(), ' ', '-');
                bases.push_back(hy);
            }
            for (const auto &b : bases) {
                add(b);
                add(ascii_lower(b));
                add(ascii_capitalize(b));
            }
        }
        for (const auto &form : forms) f->insert(form);
        // For every node, the pieces that continue along the trie from it.
        std::vector<std::pair<int, std::string>> stack;
        for (size_t n = 0; n < f->nodes.size(); ++n) {
            auto &dst = f->nodes[n].pieces;
            stack.clear();
            stack.emplace_back(static_cast<int>(n), std::string());
            while (!stack.empty()) {
                auto [node, path] = stack.back();
                stack.pop_back();
                if (!path.empty()) {
                    auto it = piece_ids_.find(path);
                    if (it != piece_ids_.end()) dst.push_back(it->second);
                    // Pieces that complete a term here and carry on with more
                    // letters of the same word.
                    if (f->nodes[static_cast<size_t>(node)].term_end) {
                        auto lo = std::lower_bound(sorted_pieces_.begin(), sorted_pieces_.end(),
                                                   std::make_pair(path, int32_t(-1)));
                        for (; lo != sorted_pieces_.end() && lo->first.compare(0, path.size(), path) == 0; ++lo) {
                            if (lo->first.size() == path.size()) continue;
                            const unsigned char c = static_cast<unsigned char>(lo->first[path.size()]);
                            const bool letter = c >= 0x80 ? c != 0xE2 : std::isalnum(c) != 0;
                            if (letter) f->nodes[n].overflow.push_back(lo->second);
                        }
                    }
                }
                if (path.size() >= max_piece_len_) continue;
                for (const auto &e : f->nodes[static_cast<size_t>(node)].next)
                    stack.emplace_back(e.second, path + static_cast<char>(e.first));
            }
            std::sort(dst.begin(), dst.end());
            dst.erase(std::unique(dst.begin(), dst.end()), dst.end());
            auto &ov = f->nodes[n].overflow;
            std::sort(ov.begin(), ov.end());
            ov.erase(std::unique(ov.begin(), ov.end()), ov.end());
            // A piece that also continues another term is not an overflow.
            ov.erase(std::remove_if(ov.begin(), ov.end(),
                                    [&](int32_t id) { return std::binary_search(dst.begin(), dst.end(), id); }),
                     ov.end());
        }
        size_t bytes = sizeof(Fusion);
        for (const auto &n : f->nodes)
            bytes += sizeof(n) + n.next.size() * sizeof(n.next[0]) + (n.pieces.size() + n.overflow.size()) * 4;
        f->bytes = bytes;
        return f;
    }

    static float start_ratio() {
        static const float r = [] {
            const char *e = std::getenv("PARLANCE_VOCAB_START_RATIO");
            return e ? static_cast<float>(std::atof(e)) : 0.35f;
        }();
        return r;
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
        p.n_threads = n_threads_;
        DecodeOutput out;
        decode(p, out);
    }

    parakeet_context *ctx_ = nullptr;
    std::vector<parakeet_state *> states_;
    std::vector<parakeet_state *> free_;
    std::mutex pool_m_;
    std::condition_variable pool_cv_;
    bool released_ = false;
    std::mutex bias_m_;
    std::deque<std::pair<std::string, std::shared_ptr<const Fusion>>> fusion_cache_;
    std::vector<std::string> pieces_;
    std::unordered_map<std::string, int32_t> piece_ids_;
    std::vector<int32_t> word_inner_;
    std::vector<std::pair<std::string, int32_t>> sorted_pieces_;
    size_t max_piece_len_ = 1;
    std::atomic<uint64_t> *mem_counter_ = nullptr;
    uint64_t file_bytes_ = 0;
    uint64_t weights_bytes_ = 0;
    uint64_t state_bytes_ = 0;
    int n_vocab_ = 0;
    int n_audio_layer_ = 0;
    bool multilingual_ = true;
    int n_threads_ = 4;
};

} // namespace

std::shared_ptr<BackendModel> load_parakeet_model(const std::string &path, const LoadOptions &opt) {
    install_backend_log_hook();
    auto m = std::make_shared<ParakeetModel>();
    m->load(path, opt);
    return m;
}

uint64_t estimate_parakeet_model_bytes(uint64_t file_bytes, int n_states) {
    // Pre-load estimate; replaced by parakeet's own buffer reports once loaded.
    const uint64_t per_state = 420ull << 20; // v3: encoder compute buffer for 50 s (~340 MB) + decode graphs
    return file_bytes + per_state * static_cast<uint64_t>(std::max(1, n_states));
}

bool parakeet_backend_available() { return true; }

#else // !PARLANCE_HAVE_PARAKEET

std::shared_ptr<BackendModel> load_parakeet_model(const std::string &path, const LoadOptions &) {
    if (file_size_utf8(path) < 0) fail(PARLANCE_ERR_MODEL_NOT_FOUND, "cannot open model file '" + path + "'");
    fail(PARLANCE_ERR_UNSUPPORTED, "this build has no Parakeet backend (PARLANCE_PARAKEET=OFF)");
}
uint64_t estimate_parakeet_model_bytes(uint64_t file_bytes, int) { return file_bytes; }
bool parakeet_backend_available() { return false; }

#endif

} // namespace parlance
