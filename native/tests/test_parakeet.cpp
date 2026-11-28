// Real-model tests for the Parakeet TDT backend (skipped with exit code 77
// when none of models/ggml-parakeet-ultra-q6_k.bin (the product model),
// -ultra-q8_0, ggml-parakeet-tdt-0.6b-v3-q8_0 or -q4_k is there):
//   - model info: family and capabilities
//   - jfk.wav
//   - first words at the very start of the stream (Silero)
//   - fast speech (1.5x) is not rejected by a guard
//   - fleurs-de-01677 with en,de: German text and label (estimated from text)
//   - switch-00 (English sentence, then German): one label per utterance
//   - mixed clips with vocabulary: fusion + correction find the terms
//   - languages outside the model's 25 -> UNSUPPORTED
//   - cancel mid-decode: the decode stops within a graph node, no FINAL
//   - two sessions decoding at the same time
#include "test_util.h"

#include "common.h"
#include "text.h"
#include "wav.h"

#include <map>

#ifndef PARLANCE_REPO_ROOT
#define PARLANCE_REPO_ROOT "."
#endif

namespace {

std::string root() {
    const char *e = std::getenv("PARLANCE_REPO_ROOT");
    return e ? e : PARLANCE_REPO_ROOT;
}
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

// Term found as a whole-word sequence after normalisation (bench/wer.py
// term_hits: hyphens separate words there).
bool has_term(const std::string &text, const std::string &term) {
    auto words = [](std::string s) {
        std::replace(s.begin(), s.end(), '-', ' ');
        std::string out = " ";
        for (const auto &w : norm_words(s)) out += w + " ";
        return out;
    };
    return words(text).find(words(term)) != std::string::npos;
}

std::string read_text(const std::string &p) {
    std::string s;
    if (std::FILE *f = std::fopen(p.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
        std::fclose(f);
    }
    return parlance::trim_ws(s);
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

struct RunOpts {
    const char *languages = "en";
    std::vector<const char *> vocab;
    double speed = 0; // 0 = as fast as possible
    bool partials = false;
    int vad = PARLANCE_VAD_AUTO;
};

struct RunResult {
    std::string text;
    std::vector<std::string> languages; // one per FINAL with text
    std::vector<float> lang_conf;
    int partials = 0;
    int vocab_words = 0; // words flagged PARLANCE_WORD_FLAG_VOCABULARY
    int errors = 0;
};

RunResult run(parlance_engine *e, const WavData &wav, const RunOpts &o) {
    parlance_session_config c = t::session_config("pk");
    c.input_sample_rate = uint32_t(wav.sample_rate);
    c.languages = o.languages;
    c.partials = o.partials;
    c.vad_mode = o.vad;
    c.word_details = 1;
    c.context.vocabulary = o.vocab.empty() ? nullptr : o.vocab.data();
    c.context.vocabulary_count = uint32_t(o.vocab.size());
    parlance_session *s = t::open(e, c);
    RunResult r;
    const double t0 = t::now_ms();
    auto handle = [&](parlance_event *ev) {
        if (ev->kind == PARLANCE_EVENT_PARTIAL) {
            r.partials++;
        } else if (ev->kind == PARLANCE_EVENT_FINAL && ev->text[0]) {
            if (!r.text.empty()) r.text += " ";
            r.text += ev->text;
            r.languages.push_back(ev->language);
            r.lang_conf.push_back(ev->language_confidence);
            for (uint32_t i = 0; ev->words && i < ev->word_count; ++i)
                if (ev->words[i].flags & PARLANCE_WORD_FLAG_VOCABULARY) r.vocab_words++;
        } else if (ev->kind == PARLANCE_EVENT_ERROR) {
            std::fprintf(stderr, "error event: %s\n", ev->message);
            r.errors++;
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
        REQUIRE(parlance_session_poll(s, 120000, &ev) == PARLANCE_OK && ev);
        const bool done = ev->kind == PARLANCE_EVENT_FINISHED;
        handle(ev);
        if (done) break;
    }
    parlance_session_close(s);
    return r;
}

std::string join(const std::vector<std::string> &v) {
    std::string s;
    for (const auto &x : v) s += (s.empty() ? "" : ",") + x;
    return s;
}

} // namespace

int main() {
    // The recommended model first (Parakeet Ultra, converted by
    // tools/convert), then the v3 files.
    std::string model;
    for (const char *m : {"ggml-parakeet-ultra-q6_k.bin", "ggml-parakeet-ultra-q8_0.bin",
                          "ggml-parakeet-tdt-0.6b-v3-q8_0.bin", "ggml-parakeet-tdt-0.6b-v3-q4_k.bin"}) {
        model = root() + "/models/" + m;
        if (exists(model)) break;
    }
    const std::string jfk_p = root() + "/native/third_party/whisper.cpp/samples/jfk.wav";
    if (!exists(model) || !exists(jfk_p)) {
        std::printf("test_parakeet: SKIPPED (Parakeet model or samples missing under %s)\n", root().c_str());
        return 77;
    }
    std::string silero = root() + "/models/ggml-silero-v6.2.0.bin";
    if (!exists(silero)) silero = root() + "/models/ggml-silero-v5.1.2.bin";
    const bool have_silero = exists(silero);

    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    ec.num_threads = 3; // x 2 workers: stays below the core count (ggml barriers spin)
    ec.max_parallel_decodes = 2;
    if (have_silero) ec.vad_model_path = silero.c_str();
    parlance_engine *e = nullptr;
    REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
    parlance_model_config mc;
    parlance_model_config_init(&mc);
    mc.id = "pk";
    mc.path = model.c_str();
    if (parlance_engine_load_model(e, &mc) != PARLANCE_OK) {
        std::fprintf(stderr, "load %s: %s\n", model.c_str(), parlance_last_error_message());
        return 1;
    }

    // 0. An interrupted download is refused (100 bytes short: the file ends
    //    inside the last tensor, which the vendored loader does not notice).
    t::check_truncated_model_refused(e, model, 100);

    // 1. Model info.
    {
        parlance_model_info info;
        std::memset(&info, 0, sizeof(info));
        info.struct_size = sizeof(info);
        CHECK_ST(parlance_engine_get_model_info(e, "pk", &info), PARLANCE_OK);
        std::printf("model: %s family=%s type=%s caps=0x%x memory=%llu MiB load=%u ms\n", model.c_str(), info.family,
                    info.type, info.capabilities, static_cast<unsigned long long>(info.memory_bytes >> 20), info.load_ms);
        CHECK(std::string(info.family) == "parakeet");
        CHECK(std::string(info.type) == "parakeet-tdt-0.6b-v3");
        CHECK(info.capabilities == PARLANCE_MODEL_CAP_VOCAB_BIAS);
        CHECK(info.multilingual == 1);
    }

    // 1b. A truncated Parakeet file (valid header, tensors cut) -> MODEL_INVALID,
    //     and nothing stays accounted.
    {
        const std::string trunc = "parlance_test_parakeet_truncated.bin";
        std::FILE *in = std::fopen(model.c_str(), "rb");
        std::FILE *out = std::fopen(trunc.c_str(), "wb");
        REQUIRE(in && out);
        std::vector<char> buf(size_t(12) << 20);
        const size_t n = std::fread(buf.data(), 1, buf.size(), in);
        REQUIRE(std::fwrite(buf.data(), 1, n, out) == n);
        std::fclose(in);
        std::fclose(out);
        parlance_engine_stats st0;
        st0.struct_size = sizeof(st0);
        parlance_engine_get_stats(e, &st0);
        parlance_model_config bc;
        parlance_model_config_init(&bc);
        bc.id = "bad";
        bc.path = trunc.c_str();
        CHECK_ST(parlance_engine_load_model(e, &bc), PARLANCE_ERR_MODEL_INVALID);
        parlance_engine_stats st1;
        st1.struct_size = sizeof(st1);
        parlance_engine_get_stats(e, &st1);
        CHECK_EQ(st1.memory_bytes, st0.memory_bytes);
        std::remove(trunc.c_str());
    }

    // 2. Languages: the model's own set only.
    {
        // A known code the model does not have -> UNSUPPORTED (as a non-en
        // code on an English-only whisper model); an unknown code is still
        // INVALID_CONFIG.
        const std::pair<const char *, parlance_status> bad[] = {
            {"ja", PARLANCE_ERR_UNSUPPORTED}, {"en,ja", PARLANCE_ERR_UNSUPPORTED}, {"xx", PARLANCE_ERR_INVALID_CONFIG}};
        for (const auto &b : bad) {
            parlance_session_config c = t::session_config("pk");
            c.languages = b.first;
            parlance_session *s = nullptr;
            CHECK_ST(parlance_session_open(e, &c, &s), b.second);
            if (s) parlance_session_close(s);
        }
        parlance_session_config ci = t::session_config("pk");
        ci.languages = "en,de";
        ci.initial_language = "ja";
        parlance_session *si = nullptr;
        CHECK(parlance_session_open(e, &ci, &si) != PARLANCE_OK);
        if (si) parlance_session_close(si);
        parlance_session_config c = t::session_config("pk");
        c.languages = "de,fr,es,uk";
        parlance_session *s = nullptr;
        CHECK_ST(parlance_session_open(e, &c, &s), PARLANCE_OK);
        if (s) parlance_session_close(s);
    }

    const WavData jfk = load(jfk_p);
    const std::string jfk_ref =
        "And so, my fellow Americans, ask not what your country can do for you, ask what you can do for your country.";

    // 3. jfk.wav, batch and realtime with partials.
    {
        RunOpts o;
        RunResult r = run(e, jfk, o);
        std::printf("[jfk] %s [%s]\n", r.text.c_str(), join(r.languages).c_str());
        CHECK(wer(jfk_ref, r.text) <= 0.10);
        CHECK(!r.languages.empty() && r.languages[0] == "en");
        o.partials = true;
        o.speed = 1.0;
        RunResult rr = run(e, jfk, o);
        std::printf("[jfk realtime] %d partials: %s\n", rr.partials, rr.text.c_str());
        CHECK(rr.partials >= 3);
        CHECK(wer(jfk_ref, rr.text) <= 0.10);
    }

    // 4. First words at the very start of the stream.
    if (have_silero) {
        struct Start {
            const char *file, *second, *next;
        };
        const Start starts[] = {{"fleurs-en-01769", "built", "by"}, {"fleurs-en-01936", "perry", "stated"}};
        for (const auto &c : starts) {
            const std::string p = root() + "/bench/data/en/" + c.file + ".wav";
            if (!exists(p)) {
                std::printf("%s skipped (bench clip missing)\n", c.file);
                continue;
            }
            RunOpts o;
            o.vad = PARLANCE_VAD_SILERO;
            RunResult r = run(e, load(p), o);
            const auto words = norm_words(r.text);
            std::printf("[onset] %s: %s\n", c.file, r.text.c_str());
            // The first word is there (Ultra hears "Kerry" for "Perry": a
            // substitution, not a lost onset).
            CHECK(words.size() >= 2 && (words[0] == c.second || words[1] == c.next));
        }
    } else {
        std::printf("onset tests skipped: no Silero model\n");
    }

    // 4a. Regression (pass 6): first words of LATER utterances. Three FLEURS
    //     clips of very different levels (-65, -29, -64 dBFS) with 1.6 s of
    //     digital silence after each. Silero confirmed the third onset 0.5 s
    //     late and "Built by" went to the previous utterance's context; the
    //     energy VAD's gate, still following the loud second clip, blanked
    //     five seconds of the quiet third one.
    {
        const char *parts[] = {"/bench/data/en/fleurs-en-01812.wav", "/bench/data/de/fleurs-de-01677.wav",
                               "/bench/data/en/fleurs-en-01769.wav"};
        WavData three;
        three.sample_rate = 16000;
        three.channels = 1;
        std::string ref;
        bool have = true;
        for (const char *pth : parts) {
            const std::string p = root() + pth;
            if (!exists(p)) {
                have = false;
                break;
            }
            const WavData w = load(p);
            REQUIRE(w.sample_rate == 16000);
            three.mono.insert(three.mono.end(), w.mono.begin(), w.mono.end());
            three.mono.insert(three.mono.end(), size_t(16000) * 16 / 10, 0.0f);
            ref += (ref.empty() ? "" : " ") + read_text(p.substr(0, p.size() - 4) + ".txt");
        }
        if (have) {
            const char *firsts[] = {"while", "heute", "built"};
            for (int vad : {PARLANCE_VAD_SILERO, PARLANCE_VAD_ENERGY}) {
                if (vad == PARLANCE_VAD_SILERO && !have_silero) continue;
                RunOpts o;
                o.vad = vad;
                o.languages = "en,de";
                parlance_session_config c = t::session_config("pk");
                c.languages = o.languages;
                c.vad_mode = vad;
                c.partials = 0;
                parlance_session *s = t::open(e, c);
                t::push_all(s, three.mono);
                parlance_session_finish(s);
                std::vector<std::string> finals;
                std::vector<uint32_t> joins;
                auto evs = t::poll_until(s, [](const t::Ev &v) { return v.kind == PARLANCE_EVENT_FINISHED; }, 60000);
                for (const auto &v : evs)
                    if (v.kind == PARLANCE_EVENT_FINAL && !v.text.empty()) finals.push_back(v.text);
                parlance_session_close(s);
                std::string all;
                for (const auto &f : finals) all += (all.empty() ? "" : " ") + f;
                const double w = wer(ref, all);
                std::printf("[three clips, vad %d] %zu finals, WER %.3f\n", vad, finals.size(), w);
                for (const auto &f : finals) std::printf("   %s\n", f.c_str());
                CHECK(finals.size() == 3);
                for (size_t i = 0; i < finals.size() && i < 3; ++i) {
                    const auto ws = norm_words(finals[i]);
                    CHECK(!ws.empty() && ws[0] == firsts[i]);
                }
                CHECK(w <= 0.12);
            }
        }
    }

    // 4b. Fast speech survives the guard: fleurs-en-01936 played 1.5x fast
    //     (declared 24 kHz; 44 words in 8.4 s, ~6 s voiced) was rejected by
    //     the words-per-second bound before it was limited to prompt backends.
    {
        const std::string p = root() + "/bench/data/en/fleurs-en-01936.wav";
        if (exists(p)) {
            WavData fast = load(p);
            fast.sample_rate = fast.sample_rate * 3 / 2;
            for (int vad : {PARLANCE_VAD_OFF, PARLANCE_VAD_ENERGY}) {
                RunOpts o;
                o.vad = vad;
                RunResult r = run(e, fast, o);
                std::printf("[fast 1.5x vad %d] %s\n", vad, r.text.c_str());
                CHECK(norm_words(r.text).size() >= 35);
                CHECK(has_term(r.text, "South Carolina primary"));
            }
        }
    }

    // 5. German with en,de: the label is estimated from the text.
    const std::string de_p = root() + "/bench/data/de/fleurs-de-01677.wav";
    if (exists(de_p)) {
        RunOpts o;
        o.languages = "en,de";
        RunResult r = run(e, load(de_p), o);
        const double w = wer(read_text(de_p.substr(0, de_p.size() - 4) + ".txt"), r.text);
        std::printf("[de en,de] %s [%s] WER %.3f\n", r.text.c_str(), join(r.languages).c_str(), w);
        CHECK(w <= 0.25);
        CHECK(!r.languages.empty());
        for (size_t i = 0; i < r.languages.size(); ++i) {
            CHECK(r.languages[i] == "de");
            CHECK(r.lang_conf[i] > 0.5f && r.lang_conf[i] <= 0.9f);
        }
    } else {
        std::printf("fleurs-de-01677 skipped (bench clip missing)\n");
    }

    // 6. Switch clip: English sentence, pause, German sentence. Never one
    //    decode across both (the model drops a language), and each utterance
    //    carries its own label.
    const std::string sw_p = root() + "/bench/data/switch/switch-00.wav";
    if (exists(sw_p) && have_silero) {
        RunOpts o;
        o.languages = "en,de";
        o.vad = PARLANCE_VAD_SILERO;
        RunResult r = run(e, load(sw_p), o);
        const double w = wer(read_text(sw_p.substr(0, sw_p.size() - 4) + ".txt"), r.text);
        std::printf("[switch-00] %s [%s] WER %.3f\n", r.text.c_str(), join(r.languages).c_str(), w);
        CHECK(w <= 0.20);
        CHECK(r.languages.size() >= 2);
        if (r.languages.size() >= 2) {
            CHECK(r.languages.front() == "en");
            CHECK(r.languages.back() == "de");
        }
        CHECK(has_term(r.text, "cultural determinism"));
        CHECK(has_term(r.text, "Die Romantik"));
    } else {
        std::printf("switch-00 skipped (bench clip or Silero missing)\n");
    }

    // 7. Vocabulary on mixed dev speech: fusion + correction.
    {
        struct Case {
            const char *file;
            const char *langs;
            std::vector<const char *> terms;
        };
        const Case cases[] = {{"synth-en-03", "en,de", {"useEffect", "AbortController"}},
                              {"synth-de-15", "en,de", {"npm run lint", "npm run typecheck", "Merge Request"}}};
        for (const auto &c : cases) {
            const std::string p = root() + "/bench/data/mixed/" + c.file + ".wav";
            if (!exists(p)) {
                std::printf("%s skipped (bench clip missing)\n", c.file);
                continue;
            }
            const WavData w = load(p);
            RunOpts o;
            o.languages = c.langs;
            RunResult r0 = run(e, w, o);
            o.vocab = c.terms;
            RunResult r1 = run(e, w, o);
            int h0 = 0, h1 = 0;
            for (const char *term : c.terms) {
                h0 += has_term(r0.text, term);
                h1 += has_term(r1.text, term);
            }
            std::printf("[vocab] %s no vocab (%d/%zu): %s\n[vocab] %s vocab    (%d/%zu, %d flagged): %s\n", c.file, h0,
                        c.terms.size(), r0.text.c_str(), c.file, h1, c.terms.size(), r1.vocab_words, r1.text.c_str());
            CHECK(h1 == int(c.terms.size()));
            CHECK(h1 > h0);
            CHECK(r1.vocab_words >= 1);
            CHECK(r0.vocab_words == 0);
        }
    }

    // 7b. Pass 7: the vocabulary search (TDT beam) must not drop words or
    //     corrupt word timings where no term is spoken. A vocabulary that is
    //     not in the audio switches the search on; the result is compared
    //     with plain greedy decoding (no vocabulary) of the same audio.
    {
        auto words_of_run = [&](const WavData &w, std::vector<const char *> vocab, const char *langs) {
            parlance_session_config c = t::session_config("pk");
            c.input_sample_rate = uint32_t(w.sample_rate);
            c.languages = langs;
            c.partials = 0;
            c.word_details = 1;
            c.cleanup = PARLANCE_CLEANUP_OFF;
            c.context.vocabulary = vocab.empty() ? nullptr : vocab.data();
            c.context.vocabulary_count = uint32_t(vocab.size());
            parlance_session *s = t::open(e, c);
            t::push_all(s, w.mono, size_t(w.sample_rate) / 10);
            parlance_session_finish(s);
            std::vector<std::pair<std::string, std::pair<uint32_t, uint32_t>>> out;
            const double end = t::now_ms() + 60000;
            bool done = false;
            while (!done && t::now_ms() < end) {
                parlance_event *ev = nullptr;
                if (parlance_session_poll(s, 50, &ev) != PARLANCE_OK || !ev) continue;
                if (ev->kind == PARLANCE_EVENT_FINAL)
                    for (uint32_t i = 0; ev->words && i < ev->word_count; ++i)
                        out.push_back({parlance::normalize_text(ev->words[i].text),
                                       {ev->words[i].start_ms, ev->words[i].end_ms}});
                done = ev->kind == PARLANCE_EVENT_FINISHED;
                parlance_event_free(ev);
            }
            parlance_session_close(s);
            return out;
        };
        const std::string de_clip = root() + "/bench/data/de/fleurs-de-01677.wav";
        std::vector<std::pair<WavData, const char *>> clips = {{jfk, "en"}};
        if (exists(de_clip)) clips.push_back({load(de_clip), "de"});
        for (const auto &cl : clips) {
            const auto greedy = words_of_run(cl.first, {}, cl.second);
            const auto search = words_of_run(cl.first, {"Kubernetes", "PostgreSQL", "useEffect", "Dockerfile"}, cl.second);
            std::string g, b;
            for (const auto &x : greedy) g += x.first + " ";
            for (const auto &x : search) b += x.first + " ";
            const double w = wer(g, b);
            int max_shift = 0;
            if (greedy.size() == search.size())
                for (size_t i = 0; i < greedy.size(); ++i)
                    if (greedy[i].first == search[i].first)
                        max_shift = std::max({max_shift, std::abs(int(greedy[i].second.first) - int(search[i].second.first)),
                                              std::abs(int(greedy[i].second.second) - int(search[i].second.second))});
            std::printf("[search, no term spoken] %s: %zu vs %zu words, WER vs greedy %.3f, max timing shift %d ms\n",
                        cl.second, greedy.size(), search.size(), w, max_shift);
            CHECK(!greedy.empty());
            CHECK(w <= 0.05);
            CHECK(search.size() + 1 >= greedy.size());
            CHECK(max_shift <= 80);
        }
    }

    // 8. Cancel mid-decode: ~20 s in one utterance (VAD off), cancel while
    //    the encoder runs; the decode job must end within a graph node, not
    //    after the window. (Not jfk twice: the repetition cutter keeps one
    //    copy of a verbatim 8+-word repeat inside one decode, by design.)
    {
        WavData two;
        two.sample_rate = jfk.sample_rate;
        two.channels = 1;
        two.mono = jfk.mono;
        std::string ref = jfk_ref;
        const std::string more_p = root() + "/bench/data/en/fleurs-en-01769.wav";
        if (exists(more_p)) {
            const WavData more = load(more_p);
            REQUIRE(more.sample_rate == jfk.sample_rate);
            two.mono.insert(two.mono.end(), more.mono.begin(), more.mono.end());
            ref += " " + read_text(more_p.substr(0, more_p.size() - 4) + ".txt");
        } else {
            two.mono.insert(two.mono.end(), jfk.mono.begin(), jfk.mono.end());
            ref = ""; // see above: no WER check
        }
        RunOpts o;
        o.vad = PARLANCE_VAD_OFF;
        const double c0 = t::now_ms();
        RunResult full = run(e, two, o);
        const double full_ms = t::now_ms() - c0;
        std::printf("[cancel] calibration (%.1f s, uncancelled): %s\n", double(two.mono.size()) / two.sample_rate,
                    full.text.c_str());
        if (!ref.empty()) CHECK(wer(ref, full.text) <= 0.15);

        parlance_session_config c = t::session_config("pk");
        c.input_sample_rate = uint32_t(two.sample_rate);
        c.vad_mode = PARLANCE_VAD_OFF;
        c.partials = 0;
        parlance_session *s = t::open(e, c);
        t::push_all(s, two.mono, size_t(two.sample_rate));
        CHECK_ST(parlance_session_finish(s), PARLANCE_OK);
        const double wait_end = t::now_ms() + 5000;
        while (t::counts().jobs == 0 && t::now_ms() < wait_end) t::sleep_ms(1);
        t::sleep_ms(int(std::min(300.0, full_ms / 4)));
        const double tc = t::now_ms();
        CHECK_ST(parlance_session_cancel(s), PARLANCE_OK);
        while (t::counts().jobs > 0 && t::now_ms() < tc + 10000) t::sleep_ms(1);
        const double stop_ms = t::now_ms() - tc;
        auto evs = t::poll_until(s, [](const t::Ev &v) { return v.kind == PARLANCE_EVENT_CANCELLED; }, 5000);
        bool final_text = false;
        for (const auto &v : evs)
            if (v.kind == PARLANCE_EVENT_FINAL && !v.text.empty()) final_text = true;
        std::printf("[cancel] full decode %.0f ms; cancel -> no decode job %.0f ms\n", full_ms, stop_ms);
        CHECK(t::has_kind(evs, PARLANCE_EVENT_CANCELLED));
        CHECK(!final_text);
        CHECK(stop_ms < 500 && stop_ms < full_ms / 2);
        parlance_session_close(s);
        // The state went back to the pool: the next decode works.
        RunResult after = run(e, jfk, RunOpts{});
        CHECK(wer(jfk_ref, after.text) <= 0.10);
    }

    // 9. Two sessions at once (two workers, two pooled states).
    if (exists(de_p)) {
        const WavData de = load(de_p);
        const std::string de_ref = read_text(de_p.substr(0, de_p.size() - 4) + ".txt");
        RunResult ra, rb;
        std::thread ta([&] {
            RunOpts o;
            o.speed = 2.0;
            o.partials = true;
            for (int i = 0; i < 2; ++i) ra = run(e, jfk, o);
        });
        std::thread tb([&] {
            RunOpts o;
            o.languages = "en,de";
            o.speed = 2.0;
            o.partials = true;
            for (int i = 0; i < 2; ++i) rb = run(e, de, o);
        });
        ta.join();
        tb.join();
        std::printf("[concurrent] jfk: %s\n[concurrent] de:  %s [%s]\n", ra.text.c_str(), rb.text.c_str(),
                    join(rb.languages).c_str());
        CHECK(wer(jfk_ref, ra.text) <= 0.10);
        CHECK(wer(de_ref, rb.text) <= 0.25);
        CHECK(!rb.languages.empty() && rb.languages[0] == "de");
        CHECK(ra.errors == 0 && rb.errors == 0);
    }

    parlance_engine_destroy(e);

    // 10. Built-in Silero (pass 6): no vad_model_path, vad_mode AUTO. A pure
    //     tone is speech to the energy VAD but not to Silero: no utterance.
    {
        parlance_engine_config ec2;
        parlance_engine_config_init(&ec2);
        ec2.num_threads = 3;
        parlance_engine *e2 = nullptr;
        REQUIRE(parlance_engine_create(&ec2, &e2) == PARLANCE_OK);
        parlance_model_config mc2;
        parlance_model_config_init(&mc2);
        mc2.id = "pk";
        mc2.path = model.c_str();
        REQUIRE(parlance_engine_load_model(e2, &mc2) == PARLANCE_OK);
        for (int vad : {PARLANCE_VAD_AUTO, PARLANCE_VAD_ENERGY}) {
            parlance_session_config c = t::session_config("pk");
            c.vad_mode = vad;
            c.partials = 0;
            parlance_session *s = t::open(e2, c);
            std::vector<float> a = t::tone(2.0);
            t::append(a, t::silence(1.0));
            t::push_all(s, a);
            parlance_session_finish(s);
            auto evs = t::poll_until(s, [](const t::Ev &v) { return v.kind == PARLANCE_EVENT_FINISHED; }, 30000);
            const bool started = t::has_kind(evs, PARLANCE_EVENT_SPEECH_START);
            std::printf("[built-in VAD] vad_mode %d, 2 s tone: %s\n", vad, started ? "speech" : "no speech");
            CHECK(started == (vad == PARLANCE_VAD_ENERGY));
            parlance_session_close(s);
        }
        parlance_engine_destroy(e2);
    }
    const auto cnt = t::counts();
    CHECK_EQ(cnt.jobs, 0);
    CHECK_EQ(cnt.models, 0);
    return t::finish("test_parakeet");
}
