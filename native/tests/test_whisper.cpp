// Real-model tests (skipped with exit code 77 when models are missing):
//   - streaming transcript of jfk.wav vs whisper's plain full-file result
//   - elastic audio_ctx on/off agreement (and timing)
//   - vocabulary biasing fixes otherwise-missed terms
//   - language pinned vs allow-list
//   - silence / noise yields no text
//   - realtime-paced run emits partials before the final
//   - Silero VAD path
//   - tiny + Silero + en,de on a German clip that once came out empty
//   - phrase commits vs one-shot decoding on jfk.wav (seams)
//   - Silero: speech at the very start of the stream keeps its first word
#include "test_util.h"

#include "common.h"
#include "text.h"
#include "wav.h"
#include "whisper.h"

#include <map>

#ifndef PARLANCE_REPO_ROOT
#define PARLANCE_REPO_ROOT "."
#endif

namespace {

std::string root() {
    const char *e = std::getenv("PARLANCE_REPO_ROOT");
    return e ? e : PARLANCE_REPO_ROOT;
}
std::string model_path(const char *name) { return root() + "/models/" + name; }
bool exists(const std::string &p) {
    std::FILE *f = std::fopen(p.c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

std::vector<std::string> norm_words(const std::string &s) {
    std::vector<std::string> out;
    for (const auto &w : parlance::split_words(parlance::normalize_text(s))) out.push_back(w.text);
    return out;
}

double wer(const std::string &ref, const std::string &hyp) {
    auto r = norm_words(ref), h = norm_words(hyp);
    std::vector<size_t> prev(h.size() + 1), cur(h.size() + 1);
    for (size_t j = 0; j <= h.size(); ++j) prev[j] = j;
    for (size_t i = 1; i <= r.size(); ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= h.size(); ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (r[i - 1] == h[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return r.empty() ? (h.empty() ? 0.0 : 1.0) : double(prev[h.size()]) / double(r.size());
}

void quiet_log(enum ggml_log_level, const char *, void *) {}

std::string plain_whisper(const std::string &model, const std::vector<float> &pcm16k) {
    whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = false;
    whisper_context *ctx = whisper_init_from_file_with_params(model.c_str(), cp);
    REQUIRE(ctx);
    whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    p.print_progress = false;
    p.print_realtime = false;
    p.language = "en";
    p.n_threads = 4;
    REQUIRE(whisper_full(ctx, p, pcm16k.data(), int(pcm16k.size())) == 0);
    std::string text;
    for (int i = 0; i < whisper_full_n_segments(ctx); ++i) text += whisper_full_get_segment_text(ctx, i);
    whisper_free(ctx);
    return parlance::trim_ws(text);
}

struct RunOpts {
    const char *languages = "en";
    std::vector<const char *> vocab;
    float boost = 0;
    double speed = 0; // 0 = as fast as possible
    bool partials = true;
    int vad = PARLANCE_VAD_ENERGY; // these checks were written for the energy VAD (AUTO is now the built-in Silero)
    int quality = PARLANCE_QUALITY_BALANCED;
    uint32_t commit_pause = 0; // 0 = default (no pause commits)
    uint32_t cleanup = 0;      // 0 = library default
};

struct RunResult {
    std::string text;
    std::vector<std::string> languages;
    std::vector<float> lang_conf;
    int partials = 0;
    double first_partial_ms = -1;
    double final_ms = -1;
    double decode_ms = 0;
    bool stable_monotonic = true;
    bool partial_before_final = false;
};

RunResult run(parlance_engine *e, const char *model_id, const WavData &wav, const RunOpts &o) {
    parlance_session_config c = t::session_config(model_id);
    c.input_sample_rate = uint32_t(wav.sample_rate);
    c.languages = o.languages;
    c.partials = o.partials;
    c.vad_mode = o.vad;
    c.quality = o.quality;
    c.context.vocabulary = o.vocab.empty() ? nullptr : o.vocab.data();
    c.context.vocabulary_count = uint32_t(o.vocab.size());
    c.context.vocabulary_boost = o.boost;
    c.commit_pause_ms = o.commit_pause;
    c.cleanup = o.cleanup;
    parlance_session *s = t::open(e, c);
    parlance_engine_stats before;
    before.struct_size = sizeof(before);
    parlance_engine_get_stats(e, &before);
    RunResult r;
    std::string prev;
    uint32_t prev_stable = 0, prev_utt = 0;
    const double t0 = t::now_ms();
    auto handle = [&](parlance_event *ev) {
        if (ev->kind == PARLANCE_EVENT_PARTIAL) {
            r.partials++;
            if (r.first_partial_ms < 0) r.first_partial_ms = t::now_ms() - t0;
            if (ev->utterance_id == prev_utt) {
                if (ev->stable_bytes < prev_stable || std::string(ev->text).compare(0, prev_stable, prev, 0, prev_stable) != 0)
                    r.stable_monotonic = false;
            }
            prev = ev->text;
            prev_stable = ev->stable_bytes;
            prev_utt = ev->utterance_id;
        } else if (ev->kind == PARLANCE_EVENT_FINAL) {
            if (r.partials > 0) r.partial_before_final = true;
            r.final_ms = t::now_ms() - t0;
            if (ev->text[0]) {
                if (!r.text.empty()) r.text += " ";
                r.text += ev->text;
            }
            r.languages.push_back(ev->language);
            r.lang_conf.push_back(ev->language_confidence);
        } else if (ev->kind == PARLANCE_EVENT_ERROR) {
            std::fprintf(stderr, "error event: %s\n", ev->message);
        }
        parlance_event_free(ev);
    };
    const size_t chunk = size_t(wav.sample_rate) / 10;
    for (size_t p = 0; p < wav.mono.size(); p += chunk) {
        const size_t n = std::min(chunk, wav.mono.size() - p);
        if (o.speed > 0) {
            const double due = t0 + 1000.0 * double(p + n) / wav.sample_rate / o.speed;
            while (t::now_ms() < due) {
                parlance_event *ev = nullptr;
                if (parlance_session_poll(s, uint32_t(std::max(1.0, due - t::now_ms())), &ev) == PARLANCE_OK && ev) handle(ev);
            }
        }
        while (parlance_session_push_audio(s, wav.mono.data() + p, n) == PARLANCE_ERR_OVERRUN) {
            parlance_event *ev = nullptr;
            if (parlance_session_poll(s, 5, &ev) == PARLANCE_OK && ev) handle(ev);
        }
    }
    parlance_session_finish(s);
    while (true) {
        parlance_event *ev = nullptr;
        REQUIRE(parlance_session_poll(s, 60000, &ev) == PARLANCE_OK && ev);
        const bool done = ev->kind == PARLANCE_EVENT_FINISHED;
        handle(ev);
        if (done) break;
    }
    parlance_engine_stats after;
    after.struct_size = sizeof(after);
    parlance_engine_get_stats(e, &after);
    r.decode_ms = double(after.decode_ms_total - before.decode_ms_total);
    parlance_session_close(s);
    return r;
}

WavData load(const std::string &p) {
    WavData w;
    std::string err;
    if (!read_wav(p, w, err)) {
        std::fprintf(stderr, "%s\n", err.c_str());
        std::exit(1);
    }
    return w;
}

bool contains_word(const std::string &text, const std::string &word) {
    for (const auto &w : norm_words(text))
        if (w == parlance::normalize_text(word)) return true;
    return false;
}

} // namespace

int main() {
    whisper_log_set(quiet_log, nullptr);
    const std::string tiny = model_path("ggml-tiny.bin"), base = model_path("ggml-base.bin");
    const std::string jfk_p = root() + "/native/third_party/whisper.cpp/samples/jfk.wav";
    const std::string a_p = root() + "/native/tests/samples/a.wav";
    const std::string b_p = root() + "/native/tests/samples/b.wav";
    const std::string silero = model_path("ggml-silero-v5.1.2.bin");
    std::vector<std::pair<std::string, std::string>> models;
    if (exists(tiny)) models.emplace_back("tiny", tiny);
    if (exists(base)) models.emplace_back("base", base);
    if (models.empty() || !exists(jfk_p)) {
        std::printf("test_whisper: SKIPPED (models or samples missing under %s)\n", root().c_str());
        return 77;
    }
    const WavData jfk = load(jfk_p);

    t::Engine eng(1, 4); // 4 threads: ggml barriers spin, 8 on a busy 8-core box crawl
    for (const auto &m : models) eng.load(m.first.c_str(), m.second.c_str());

    // 0. An interrupted download is refused: 100 bytes short ends inside the
    //    last tensor (whisper's own loader accepts that and runs on zeros),
    //    1 MB short ends several tensors earlier.
    t::check_truncated_model_refused(eng.e, models.front().second, 100);
    t::check_truncated_model_refused(eng.e, models.front().second, size_t(1) << 20);

    for (const auto &m : models) {
        const char *id = m.first.c_str();
        // 1. Streaming vs plain whisper on the whole file.
        const std::string ref = plain_whisper(m.second, jfk.mono);
        RunOpts o;
        RunResult r = run(eng.e, id, jfk, o);
        const double w = wer(ref, r.text);
        std::printf("[%s] plain:     %s\n[%s] streaming: %s (WER vs plain %.3f, decode %.0f ms)\n", id, ref.c_str(), id,
                    r.text.c_str(), w, r.decode_ms);
        CHECK(w <= 0.10);

        // 2. Elastic audio_ctx on/off agreement on finals.
        o.partials = false;
        parlance_debug_set_elastic(0, -1, -1);
        double off_ms = 1e9, on_ms = 1e9;
        RunResult off;
        for (int rep = 0; rep < 3; ++rep) {
            off = run(eng.e, id, jfk, o);
            off_ms = std::min(off_ms, off.decode_ms);
        }
        parlance_debug_set_elastic(1, -1, -1);
        RunResult on;
        for (int rep = 0; rep < 3; ++rep) {
            on = run(eng.e, id, jfk, o);
            on_ms = std::min(on_ms, on.decode_ms);
        }
        const double w_eo = wer(off.text, on.text);
        std::printf("[%s] elastic off %.0f ms: %s\n[%s] elastic on  %.0f ms: %s (WER %.3f, speedup %.2fx)\n", id, off_ms,
                    off.text.c_str(), id, on_ms, on.text.c_str(), w_eo, off_ms / std::max(1.0, on_ms));
        CHECK(w_eo <= 0.10);
        CHECK(wer(ref, on.text) <= 0.10);

        // 4. Language: allow-list picks English with high confidence; pinned reports the pin.
        RunOpts lo;
        lo.partials = false;
        lo.languages = "en,de";
        RunResult rl = run(eng.e, id, jfk, lo);
        REQUIRE(!rl.languages.empty());
        std::printf("[%s] en,de -> %s (%.2f)\n", id, rl.languages[0].c_str(), rl.lang_conf[0]);
        CHECK(rl.languages[0] == "en");
        CHECK(rl.lang_conf[0] > 0.8f);
        CHECK(wer(ref, rl.text) <= 0.10);
        lo.languages = "de";
        RunResult rp = run(eng.e, id, jfk, lo);
        REQUIRE(!rp.languages.empty());
        CHECK(rp.languages[0] == "de");
    }

    const char *best = models.back().first.c_str(); // base if present

    // 3. Vocabulary biasing.
    if (exists(a_p) && exists(b_p)) {
        const WavData a = load(a_p), b = load(b_p);
        RunOpts plain;
        plain.partials = false;
        // a.wav says "...to Redis, no, actually Postgres": with self-correction
        // (default) the text is "...to Postgres". This checks the decode.
        plain.cleanup = PARLANCE_CLEANUP_FILLERS | PARLANCE_CLEANUP_REPEATS | PARLANCE_CLEANUP_HYGIENE;
        RunResult ra0 = run(eng.e, best, a, plain), rb0 = run(eng.e, best, b, plain);
        RunOpts bias = plain;
        bias.vocab = {"Redis", "kubectl", "useState", "Postgres"};
        RunResult ra1 = run(eng.e, best, a, bias), rb1 = run(eng.e, best, b, bias);
        std::printf("[%s] a.wav no vocab: %s\n[%s] a.wav vocab:    %s\n", best, ra0.text.c_str(), best, ra1.text.c_str());
        std::printf("[%s] b.wav no vocab: %s\n[%s] b.wav vocab:    %s\n", best, rb0.text.c_str(), best, rb1.text.c_str());
        CHECK(!contains_word(rb0.text, "kubectl"));
        CHECK(contains_word(rb1.text, "kubectl"));
        CHECK(!contains_word(ra0.text, "Redis"));
        CHECK(contains_word(ra1.text, "Redis"));
        // Trie boost vs prompt only on tiny ("use state" -> "useState").
        if (exists(tiny)) {
            RunOpts prompt_only = bias;
            prompt_only.boost = -1.0f;
            RunResult rpo = run(eng.e, "tiny", a, prompt_only);
            RunResult rbo = run(eng.e, "tiny", a, bias);
            std::printf("[tiny] a.wav prompt only: %s\n[tiny] a.wav prompt+trie: %s\n", rpo.text.c_str(), rbo.text.c_str());
            CHECK(contains_word(rbo.text, "useState"));
        }
    } else {
        std::printf("vocabulary test skipped: demo samples missing\n");
    }

    // 5. Silence and noise produce no text.
    {
        WavData sn;
        sn.sample_rate = 16000;
        sn.channels = 1;
        sn.mono = t::silence(3.0);
        t::append(sn.mono, t::noise(3.0, 0.02f));
        t::append(sn.mono, t::silence(2.0));
        for (int vad : {PARLANCE_VAD_ENERGY, PARLANCE_VAD_OFF}) {
            RunOpts o;
            o.vad = vad;
            RunResult r = run(eng.e, best, sn, o);
            std::printf("[%s] silence+noise (vad %d): '%s'\n", best, vad, r.text.c_str());
            CHECK(r.text.empty());
        }
    }

    // 6. Realtime-paced: partials before the final.
    {
        RunOpts o;
        o.speed = 1.0;
        const int64_t commits0 = t::counts().commits;
        RunResult r = run(eng.e, best, jfk, o);
        const int64_t commits = t::counts().commits - commits0;
        std::printf("[%s] realtime: %d partials, %lld commits, first partial %.0f ms, final at %.0f ms (audio 11000 ms): %s\n",
                    best, r.partials, static_cast<long long>(commits), r.first_partial_ms, r.final_ms, r.text.c_str());
        CHECK(r.partials >= 3);
        CHECK(r.partial_before_final);
        CHECK(r.stable_monotonic);
        CHECK(r.first_partial_ms > 0 && r.first_partial_ms < 3000);
        const std::string ref = plain_whisper(models.back().second, jfk.mono);
        CHECK(wer(ref, r.text) <= 0.10);
        CHECK(r.languages.size() == 1); // one FINAL
        (void)commits; // jfk's pauses are filled with crowd noise: usually no pause commit
    }

    // 6b. Phrase commits vs one-shot on real speech: jfk, 450 ms of silence
    //     (a pause commit, shorter than the endpoint), jfk again, paced in
    //     real time with partials. One FINAL; the same words as whisper's
    //     plain decode of each copy (nothing lost or repeated at the seam).
    {
        WavData two;
        two.sample_rate = jfk.sample_rate;
        two.channels = 1;
        two.mono = jfk.mono;
        two.mono.insert(two.mono.end(), size_t(jfk.sample_rate) * 45 / 100, 0.0f);
        two.mono.insert(two.mono.end(), jfk.mono.begin(), jfk.mono.end());
        RunOpts o;
        o.speed = 1.0;
        o.commit_pause = 300; // pause commits are opt-in
        const int64_t commits0 = t::counts().commits;
        RunResult r = run(eng.e, best, two, o);
        const int64_t commits = t::counts().commits - commits0;
        const std::string one = plain_whisper(models.back().second, jfk.mono);
        const double w = wer(one + " " + one, r.text);
        std::printf("[%s] jfk+pause+jfk realtime: %lld commits, %zu FINAL(s), WER vs plain x2 %.3f: %s\n", best,
                    static_cast<long long>(commits), r.languages.size(), w, r.text.c_str());
        CHECK(commits >= 1);
        CHECK(r.languages.size() == 1);
        CHECK(w <= 0.10);
    }
    eng.destroy();

    // 7. Silero VAD.
    if (exists(silero)) {
        parlance_engine_config ec;
        parlance_engine_config_init(&ec);
        ec.vad_model_path = silero.c_str();
        ec.num_threads = 4;
        parlance_engine *e = nullptr;
        REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
        parlance_model_config mc;
        parlance_model_config_init(&mc);
        mc.id = "m";
        mc.path = models.back().second.c_str();
        REQUIRE(parlance_engine_load_model(e, &mc) == PARLANCE_OK);
        RunOpts o;
        o.vad = PARLANCE_VAD_SILERO;
        RunResult r = run(e, "m", jfk, o);
        std::printf("[silero] %s\n", r.text.c_str());
        CHECK(wer(plain_whisper(models.back().second, jfk.mono), r.text) <= 0.15);

        // 8. Regression (pass 2): tiny + Silero + en,de on a German FLEURS
        //    clip. The reduced encoder context made tiny call it English with
        //    p 0.99, and the English decode came back empty (whisper's
        //    no-speech skip). The pre-pass + combined decision and the
        //    runner-up retry for voiced-but-empty results must give German text.
        const std::string de_p = root() + "/bench/data/de/fleurs-de-01677.wav";
        if (exists(tiny) && exists(de_p)) {
            parlance_model_config tc;
            parlance_model_config_init(&tc);
            tc.id = "tiny";
            tc.path = tiny.c_str();
            REQUIRE(parlance_engine_load_model(e, &tc) == PARLANCE_OK);
            const WavData de = load(de_p);
            RunOpts od;
            od.vad = PARLANCE_VAD_SILERO;
            od.languages = "en,de";
            od.partials = false;
            RunResult rd = run(e, "tiny", de, od);
            std::printf("[tiny silero en,de] fleurs-de-01677: %s -> %s\n", rd.languages.empty() ? "?" : rd.languages[0].c_str(),
                        rd.text.c_str());
            CHECK(!rd.text.empty());
            CHECK(!rd.languages.empty() && rd.languages[0] == "de");
            CHECK(norm_words(rd.text).size() >= 8); // the whole sentence (tiny spells it poorly)
            od.partials = true;
            od.speed = 1.0;
            RunResult rr = run(e, "tiny", de, od);
            std::printf("[tiny silero en,de realtime] fleurs-de-01677: %s -> %s\n",
                        rr.languages.empty() ? "?" : rr.languages[0].c_str(), rr.text.c_str());
            CHECK(!rr.text.empty());
        } else {
            std::printf("fleurs-de-01677 regression skipped (tiny or bench clip missing)\n");
        }

        // 9. Regression (pass 3): with Silero, speech right at the start of
        //    the stream lost its first word(s) (Silero confirms speech ~0.5 s
        //    late with no context; start = onset - pre-roll cut into the
        //    word). The utterance must start at the stream start.
        const std::pair<const char *, const char *> starts[] = {{"fleurs-en-01769", "built"},
                                                                {"fleurs-en-01936", "perry"}};
        for (const auto &c : starts) {
            const std::string p = root() + "/bench/data/en/" + c.first + ".wav";
            if (!exists(p)) {
                std::printf("%s onset regression skipped (bench clip missing)\n", c.first);
                continue;
            }
            const WavData w = load(p);
            RunOpts oo;
            oo.vad = PARLANCE_VAD_SILERO;
            oo.partials = false;
            RunResult rs = run(e, "m", w, oo);
            const auto words = norm_words(rs.text);
            std::printf("[silero onset] %s: %s\n", c.first, rs.text.c_str());
            CHECK(!words.empty() && words[0] == c.second);
        }
        parlance_engine_destroy(e);
    } else {
        std::printf("silero test skipped: %s missing\n", silero.c_str());
    }
    return t::finish("test_whisper");
}
