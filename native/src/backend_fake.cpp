// FakeBackend: deterministic stand-in selected by model paths "fake:...".
//
//   fake:[key=value:]...[script words]
//
//   delay=<ms>        simulated decode time (sleeps in 2 ms slices, honours abort). Default 0.
//   ms_per_word=<ms>  audio per script word. Default 250.
//   conf=<0..1>       token probability reported for every word. Default 0.9.
//   lang=<code>       language reported by detection. Default "en".
//   langp=<0..1>      probability of that language. Default 0.95.
//   multilingual=0|1  0 behaves like an English-only model. Default 1.
//   fail=<n>          every n-th backend call fails. Default 0 (never). fail=1: every
//                     decode fails (ERROR + empty FINAL). With n >= 2 a failure is
//                     hidden when it hits a speculative final (the regular decode
//                     that follows is another call) and reported when it hits a
//                     regular decode; which one a call is depends on timing.
//   transducer=0|1   1 = capabilities of the Parakeet backend (no language
//                     selection or detection, no prompt, no beam; decodes
//                     with the previous utterance as audio context). Default 0.
//   period=0|1        1 = every decoded window ends with a full stop (as
//                     Parakeet tends to write). Default 0.
//   only_lang=<code>  decodes in any other language return no text (tests the
//                     runner-up retry). Default: none.
//
// " | " separates per-utterance scripts: utterance n speaks script n (cycling
// over the scripts), once, with nothing after its last word; e.g.
// "fake:Meet on Tuesday. | No, wait, on Wednesday.". A single script cycles.
//
// A decode of a window [offset, offset + N) ms of an utterance returns script
// the script words whose start time i*ms_per_word lies in the window (cycling):
// ceil(offset/ms_per_word) .. ceil((offset+N)/ms_per_word)-1. A window from
// the utterance start returns the first ceil(N/250) words. Words ending in . ! ? close a segment.
#include "backend.h"

#include "common.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <thread>

namespace parlance {

namespace {

const char *kDefaultScript = "the quick brown fox jumps over the lazy dog";

class FakeModel : public BackendModel {
public:
    explicit FakeModel(const std::string &spec) { parse(spec); live_counters().models++; }
    ~FakeModel() override { live_counters().models--; }

    bool multilingual() const override { return multilingual_; }
    BackendCaps caps() const override {
        // Behaves like whisper (the production machinery under test), unless
        // transducer=1: then like the Parakeet backend.
        BackendCaps c;
        const bool w = !transducer_;
        c.language_select = w && multilingual_;
        c.language_detect = w && multilingual_;
        c.prompt = w;
        c.logit_bias = true; // claimed like the real backends (the fake ignores the bias)
        c.beam = w;
        c.elastic_context = w;
        c.hallucination_prone = w;
        c.audio_context = transducer_;
        return c;
    }
    const char *family() const override { return "fake"; }

    void fill_info(parlance_model_info &info) const override {
        info.multilingual = multilingual_ ? 1 : 0;
        info.file_bytes = 0;
        info.memory_bytes = 0;
        info.audio_layers = 0;
        info.text_layers = 0;
        info.vocab_size = static_cast<uint32_t>(scripts_.front().size());
        std::snprintf(info.type, sizeof(info.type), "%s", "fake");
    }

    uint64_t memory_bytes() const override { return 0; }

    void decode(const DecodeParams &p, DecodeOutput &out) override {
        const double t_start = now_ms();
        const uint64_t call = calls_.fetch_add(1) + 1;
        // Simulated compute time, abortable.
        const double until = t_start + delay_ms_;
        while (now_ms() < until) {
            if (p.abort && p.abort->load(std::memory_order_relaxed)) {
                out.aborted = true;
                out.decode_ms = now_ms() - t_start;
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (p.abort && p.abort->load()) {
            out.aborted = true;
            out.decode_ms = now_ms() - t_start;
            return;
        }
        if (!only_lang_.empty() && p.language != only_lang_) {
            // Behaves like whisper decoding speech in the wrong language and
            // dropping it as no-speech: no segments at all.
            out.decode_ms = now_ms() - t_start;
            return;
        }
        if (fail_every_ > 0 && call % static_cast<uint64_t>(fail_every_) == 0) {
            out.failed = true;
            out.error = "fake backend failure (fail=" + std::to_string(fail_every_) + ")";
            out.decode_ms = now_ms() - t_start;
            return;
        }
        const int64_t win_ms = static_cast<int64_t>(p.n_samples / kSamplesPerMs);
        // Words that start inside the window.
        // (floor division: a negative offset is left context from before the utterance)
        auto ceil_div = [](int64_t a, int64_t b) { return a >= 0 ? (a + b - 1) / b : -((-a) / b); };
        const int64_t first = ceil_div(p.window_offset_ms, ms_per_word_);
        // A word belongs to the window that contains its start, so consecutive
        // windows (phrase commits) partition the script with no gaps or repeats.
        const int64_t last = ceil_div(p.window_offset_ms + win_ms, ms_per_word_); // exclusive
        const std::vector<std::string> &script =
            scripts_[(p.utterance_id ? p.utterance_id - 1 : 0) % scripts_.size()];
        SegmentOut seg;
        seg.t0_ms = 0;
        for (int64_t i = first; i < last; ++i) {
            const int64_t ns = static_cast<int64_t>(script.size());
            // Per-utterance scripts are said once; a single script cycles.
            if (scripts_.size() > 1 && (i < 0 || i >= ns)) continue;
            const std::string &w = script[static_cast<size_t>(((i % ns) + ns) % ns)];
            TokenOut t;
            t.text = " " + w;
            t.p = conf_;
            t.plog = std::log(conf_);
            t.t0_ms = static_cast<int32_t>(i * ms_per_word_ - p.window_offset_ms);
            t.t1_ms = static_cast<int32_t>(t.t0_ms + ms_per_word_ * 4 / 5);
            if (t.t0_ms < 0) t.t0_ms = 0;
            seg.tokens.push_back(std::move(t));
            const char end = w.empty() ? '\0' : w.back();
            if (end == '.' || end == '!' || end == '?') {
                seg.t1_ms = seg.tokens.back().t1_ms;
                out.segments.push_back(std::move(seg));
                seg = SegmentOut();
                seg.t0_ms = static_cast<int32_t>((i + 1) * ms_per_word_ - p.window_offset_ms);
            }
        }
        if (!seg.tokens.empty()) {
            seg.t1_ms = static_cast<int32_t>(win_ms);
            out.segments.push_back(std::move(seg));
        }
        // period=1: like Parakeet, close every decoded window with a full stop.
        if (period_ && !out.segments.empty() && !out.segments.back().tokens.empty()) {
            std::string &t = out.segments.back().tokens.back().text;
            const char e = t.empty() ? '.' : t.back();
            if (e != '.' && e != '?' && e != '!') t += '.';
        }
        if (!p.detect_candidates.empty()) out.lang_probs = lang_probs(p.detect_candidates);
        out.decode_ms = now_ms() - t_start;
    }

    void detect_language(const DetectParams &p, DetectOutput &out) override {
        const double t0 = now_ms();
        detect_calls_.fetch_add(1);
        out.probs = lang_probs(p.candidates);
        out.audio_ctx = p.audio_ctx;
        out.ms = now_ms() - t0;
    }

    void release() override {}

private:
    std::vector<std::pair<std::string, float>> lang_probs(const std::vector<std::string> &cands) const {
        std::vector<std::pair<std::string, float>> v;
        const size_t n = cands.size();
        bool has = false;
        for (const auto &c : cands) has = has || c == lang_;
        for (const auto &c : cands) {
            float p;
            if (!has) p = 1.0f / float(n);
            else if (c == lang_) p = n == 1 ? 1.0f : langp_;
            else p = (1.0f - langp_) / float(n - 1);
            v.emplace_back(c, p);
        }
        return v;
    }
    std::atomic<uint64_t> detect_calls_{0};

    static bool is_option_key(const std::string &k) {
        static const char *keys[] = {"delay", "ms_per_word", "conf", "lang", "langp", "multilingual", "fail", "only_lang",
                                     "transducer", "period"};
        for (const char *x : keys)
            if (k == x) return true;
        return false;
    }

    void parse(const std::string &spec) {
        std::string rest = spec.substr(5); // after "fake:"
        while (!rest.empty()) {
            // Leading "key=value" tokens (separated by ':') are options; the
            // first token that is not one starts the script.
            size_t colon = rest.find(':');
            std::string token = rest.substr(0, colon);
            size_t eq = token.find('=');
            if (eq == std::string::npos || eq == 0) break;
            std::string key = token.substr(0, eq);
            bool ident = true;
            for (char ch : key) ident = ident && ((ch >= 'a' && ch <= 'z') || ch == '_');
            if (!ident) break; // not an option: the script starts here
            if (!is_option_key(key)) fail(PARLANCE_ERR_MODEL_INVALID, "fake model: unknown option '" + key + "'");
            std::string val = token.substr(eq + 1);
            rest = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
            char *endp = nullptr;
            double num = std::strtod(val.c_str(), &endp);
            const bool is_num = endp && *endp == '\0' && !val.empty();
            auto need_num = [&](double lo, double hi) {
                if (!is_num || num < lo || num > hi)
                    fail(PARLANCE_ERR_MODEL_INVALID, "fake model: bad value for '" + key + "': '" + val + "'");
                return num;
            };
            if (key == "delay") delay_ms_ = need_num(0, 600000);
            else if (key == "ms_per_word") ms_per_word_ = static_cast<int64_t>(need_num(10, 10000));
            else if (key == "conf") conf_ = static_cast<float>(need_num(0.001, 1.0));
            else if (key == "lang") lang_ = val;
            else if (key == "langp") langp_ = static_cast<float>(need_num(0, 1));
            else if (key == "multilingual") multilingual_ = need_num(0, 1) != 0;
            else if (key == "fail") fail_every_ = static_cast<int>(need_num(0, 1e9));
            else if (key == "only_lang") only_lang_ = val;
            else if (key == "transducer") transducer_ = need_num(0, 1) != 0;
            else if (key == "period") period_ = need_num(0, 1) != 0;
            else fail(PARLANCE_ERR_MODEL_INVALID, "fake model: unknown option '" + key + "'");
        }
        std::istringstream is(rest);
        std::string w;
        scripts_.emplace_back();
        while (is >> w) {
            if (w == "|") scripts_.emplace_back();
            else scripts_.back().push_back(w);
        }
        for (auto &sc : scripts_)
            if (sc.empty()) {
                std::istringstream d(kDefaultScript);
                while (d >> w) sc.push_back(w);
            }
    }

    std::vector<std::vector<std::string>> scripts_; // one per utterance (cycling)
    bool period_ = false;     // close every window with a full stop (Parakeet-like)
    bool transducer_ = false; // capabilities of the Parakeet backend (no language select/detect, prompt, beam)
    double delay_ms_ = 0;
    int64_t ms_per_word_ = 250;
    float conf_ = 0.9f;
    std::string lang_ = "en";
    float langp_ = 0.95f;
    bool multilingual_ = true;
    int fail_every_ = 0;
    std::string only_lang_;
    std::atomic<uint64_t> calls_{0};
};

} // namespace

std::shared_ptr<BackendModel> load_fake_model(const std::string &spec) {
    return std::make_shared<FakeModel>(spec);
}

} // namespace parlance
