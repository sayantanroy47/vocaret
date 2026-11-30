// Unit tests of the internal building blocks: resampler, VAD, level meter,
// text segmentation, stabiliser, hallucination guard.
#include "test_util.h"

#include "hallucinations.h"
#include "level.h"
#include "resampler.h"
#include "stabilizer.h"
#include "sysinfo.h"
#include "text.h"
#include "vad.h"

using namespace vocaret;

namespace {

double rms(const float *x, size_t n) {
    double s = 0;
    for (size_t i = 0; i < n; ++i) s += double(x[i]) * x[i];
    return std::sqrt(s / std::max<size_t>(1, n));
}

// Amplitude of frequency f in x (single-bin DFT).
double tone_amp(const std::vector<float> &x, double f, int rate, size_t skip) {
    double re = 0, im = 0;
    size_t n = 0;
    for (size_t i = skip; i < x.size() - skip; ++i, ++n) {
        double ph = 2 * 3.14159265358979 * f * double(i) / rate;
        re += x[i] * std::cos(ph);
        im += x[i] * std::sin(ph);
    }
    return 2 * std::sqrt(re * re + im * im) / double(n);
}

void test_resampler() {
    struct Case {
        int in_rate;
        double f;
        double expect_gain; // 1 = passes, 0 = must be stopped
    } cases[] = {
        {48000, 1000, 1}, {44100, 1000, 1}, {32000, 3000, 1}, {22050, 5000, 1}, {8000, 1000, 1},
        {96000, 6000, 1}, {16000, 7000, 1}, {48000, 12000, 0}, {44100, 10000, 0}, {192000, 20000, 0},
        {44101, 2000, 1}, // co-prime ratio
    };
    for (const auto &c : cases) {
        Resampler rs;
        rs.configure(c.in_rate, 16000);
        std::vector<float> in = t::tone(2.0, c.f, 0.5f, c.in_rate);
        std::vector<float> out;
        // Stream in odd-sized chunks.
        size_t p = 0, k = 0;
        while (p < in.size()) {
            size_t n = std::min<size_t>(in.size() - p, 37 + (k++ * 101) % 911);
            rs.process(in.data() + p, n, out);
            p += n;
        }
        rs.flush(out);
        const size_t expect = (in.size() * 16000 + c.in_rate - 1) / c.in_rate;
        CHECK(out.size() == expect);
        if (c.expect_gain > 0) {
            double a = tone_amp(out, c.f, 16000, 800);
            if (std::fabs(a - 0.5) > 0.03) std::fprintf(stderr, "resampler %d Hz, tone %.0f: amp %.4f\n", c.in_rate, c.f, a);
            CHECK(std::fabs(a - 0.5) < 0.03);
        } else {
            double r = rms(out.data() + 800, out.size() - 1600);
            if (r > 0.0005) std::fprintf(stderr, "resampler %d Hz, tone %.0f: leak rms %.6f\n", c.in_rate, c.f, r);
            CHECK(r < 0.0005); // > 60 dB below the 0.35 rms input
        }
    }
    // Timeline: an impulse at input t lands at output t * 16000 / in_rate.
    Resampler rs;
    rs.configure(48000, 16000);
    std::vector<float> in(48000, 0.0f);
    in[24000] = 1.0f;
    std::vector<float> out;
    rs.process(in.data(), in.size(), out);
    rs.flush(out);
    size_t peak = 0;
    for (size_t i = 0; i < out.size(); ++i)
        if (std::fabs(out[i]) > std::fabs(out[peak])) peak = i;
    CHECK(peak == 8000);
}

float mean_prob(Vad &v, const std::vector<float> &x) {
    const int F = v.frame_samples();
    const int n = int(x.size()) / F;
    std::vector<float> p(static_cast<size_t>(n));
    v.process(x.data(), n, p.data());
    double s = 0;
    for (float q : p) s += q;
    return float(s / std::max(1, n));
}

void test_energy_vad() {
    {
        EnergyVad v;
        CHECK(mean_prob(v, t::silence(2.0)) < 0.05f);
    }
    {
        EnergyVad v; // a tone from the very first sample counts as speech
        CHECK(mean_prob(v, t::tone(2.0)) > 0.8f);
    }
    {
        EnergyVad v;
        mean_prob(v, t::silence(1.0));
        CHECK(mean_prob(v, t::noise(1.0, 0.3f)) > 0.6f); // a noise burst counts
        CHECK(mean_prob(v, t::silence(1.0)) < 0.1f);
    }
    {
        EnergyVad v; // sustained stationary noise is absorbed into the floor
        mean_prob(v, t::noise(8.0, 0.05f));
        CHECK(mean_prob(v, t::noise(2.0, 0.05f, 16000, 7)) < 0.3f);
    }
    {
        EnergyVad v;
        mean_prob(v, t::silence(0.5));
        CHECK(mean_prob(v, t::speechlike(2.0)) > 0.6f);
    }
}

void test_level() {
    LevelMeter m;
    m.configure(16000);
    std::vector<float> s = t::silence(0.5);
    m.process(s.data(), s.size());
    CHECK(m.rms < 0.01f && m.peak < 0.01f);
    std::vector<float> x = t::tone(0.5, 1075.0, 0.9f);
    for (size_t p = 0; p < x.size(); p += 160) m.process(x.data() + p, 160);
    CHECK(m.rms > 0.8f);
    CHECK(m.peak > 0.9f);
    // Band 4 is centred on ~1075 Hz and dominates.
    int best = 0;
    for (int k = 1; k < VOCARET_LEVEL_BANDS; ++k)
        if (m.bands[k] > m.bands[best]) best = k;
    CHECK(best == 4);
    // Peak releases slowly, RMS faster.
    for (int i = 0; i < 10; ++i) m.process(s.data(), 160);
    CHECK(m.peak > 0.7f && m.peak < 0.95f);
    LevelSnapshot snap;
    snap.publish(m);
    float r, p, b[VOCARET_LEVEL_BANDS];
    snap.read(&r, &p, b);
    CHECK(r == m.rms && p == m.peak);
}

void test_text() {
    CHECK(normalize_text("Hello, World!") == "hello world");
    CHECK(normalize_text("Untertitel der Amara.org-Community") == "untertitel der amaraorgcommunity");
    CHECK(normalize_text("ÜBER") == "über");
    auto w = split_words("  Hello,   wonderful world ");
    CHECK(w.size() == 3);
    CHECK(w[0].text == "Hello," && w[0].sep.empty());
    CHECK(join_words(w) == "Hello, wonderful world");
    auto cjk = split_words("我们 go 東京。");
    CHECK(cjk.size() == 5);
    CHECK(join_words(cjk) == "我们 go 東京。");
    // Separator rule: prefix join is a byte prefix of the full join.
    std::string full = join_words(cjk);
    for (size_t n = 0; n <= cjk.size(); ++n) CHECK(full.compare(0, join_words(cjk, 0, n).size(), join_words(cjk, 0, n)) == 0);
    // Words from different hypotheses get a space.
    std::vector<Word> a = split_words("one two");
    std::vector<Word> b = split_words("three");
    a.insert(a.end(), b.begin(), b.end());
    CHECK(join_words(a) == "one two three");
}

std::vector<Word> W(const char *s, int t0 = 0, int step = 300) {
    auto v = split_words(s);
    for (auto &w : v) {
        w.t0_ms = t0;
        w.t1_ms = t0 + step - 50;
        t0 += step;
    }
    return v;
}

// The window's text (stable + tail) and the byte length of its settled part.
std::string stab_text(const StabState &st, uint32_t *stable_bytes) {
    std::vector<Word> all = st.stable;
    all.insert(all.end(), st.tail.begin(), st.tail.end());
    *stable_bytes = static_cast<uint32_t>(join_words(all, 0, st.stable.size()).size());
    return join_words(all);
}

void test_stabilizer() {
    StabState st;
    uint32_t sb = 0;
    CHECK(stab_update_partial(st, W("the quick"), true));
    CHECK(stab_text(st, &sb) == "the quick" && sb == 0);
    CHECK(stab_update_partial(st, W("the quick brown"), true));
    std::string t1 = stab_text(st, &sb);
    CHECK(t1 == "the quick brown");
    CHECK(sb == std::strlen("the quick"));
    // Disagreeing hypothesis: settled text stays, the new tail follows.
    CHECK(stab_update_partial(st, W("the quack brown fox"), true));
    std::string t2 = stab_text(st, &sb);
    CHECK(t2.compare(0, std::strlen("the quick"), "the quick") == 0);
    CHECK(t2 == "the quick brown fox");
    // Garbage that disagrees with most settled words is ignored.
    CHECK(stab_update_partial(st, W("the quick brown fox jumps over"), true));
    CHECK(stab_update_partial(st, W("the quick brown fox jumps over the"), true));
    uint32_t before = 0;
    stab_text(st, &before);
    CHECK(!stab_update_partial(st, W("completely different words here now"), true));
    uint32_t after = 0;
    stab_text(st, &after);
    CHECK(after == before);
    // Right-context gating: nothing ending after the limit settles.
    StabState g;
    stab_update_partial(g, W("a b c d"), true, 300);
    stab_update_partial(g, W("a b c d e"), true, 300);
    CHECK(g.stable.size() == 1);
    // Language undecided: nothing settles.
    StabState u;
    stab_update_partial(u, W("x y z"), false);
    stab_update_partial(u, W("x y z w"), false);
    CHECK(u.stable.empty());
}

void test_guard() {
    CHECK(classify_hallucination("Thank you.") == HallucinationTier::Weak);
    CHECK(classify_hallucination("Thanks for watching!") == HallucinationTier::Strong);
    CHECK(classify_hallucination("Untertitel der Amara.org-Community") == HallucinationTier::Strong);
    CHECK(classify_hallucination("Untertitelung des ZDF, 2020") == HallucinationTier::Strong);
    CHECK(classify_hallucination("Vielen Dank fürs Zuschauen.") == HallucinationTier::Strong);
    CHECK(classify_hallucination("Thank you. Thank you.") == HallucinationTier::Weak);
    CHECK(classify_hallucination("Thank you for the review") == HallucinationTier::None);
    CHECK(classify_hallucination("") == HallucinationTier::None);
    auto w = split_words("I went to the the the the the the store");
    CHECK(cut_repetition_loops(w));
    CHECK(join_words(w) == "I went to the");
    auto w2 = split_words("we can go we can go we can go we can go");
    CHECK(cut_repetition_loops(w2));
    CHECK(join_words(w2) == "we can go");
    auto w3 = split_words("no no no, that is fine");
    CHECK(!cut_repetition_loops(w3));

    // Trailing echo (turbo, reduced encoder context, fleurs-en-01812): the
    // first sentence re-read into the last 0.7 s -> dropped.
    auto timed = [](const char *text, int32_t t0, int32_t step, int32_t tail_from, int32_t tail_step) {
        auto v = split_words(text);
        for (size_t i = 0; i < v.size(); ++i) {
            const bool tail = tail_from >= 0 && int32_t(i) >= tail_from;
            const int32_t s = tail ? 8920 + (int32_t(i) - tail_from) * tail_step : t0 + int32_t(i) * step;
            v[i].t0_ms = s;
            v[i].t1_ms = s + (tail ? tail_step : step) - 10;
        }
        return v;
    };
    const char *echo = "One experimental vaccine appears to help to reduce Ebola. Mortality up until now, no drugs have "
                       "been clearly demonstrated suitable for treating existing infection. One experimental vaccine "
                       "appears to help to reduce Ebola.";
    auto e1 = timed(echo, 0, 350, 24, 80); // 9 echo words in ~0.7 s
    CHECK(cut_echo_tail(e1));
    CHECK(join_words(e1) == "One experimental vaccine appears to help to reduce Ebola. Mortality up until now, no "
                            "drugs have been clearly demonstrated suitable for treating existing infection.");
    // The same words genuinely spoken twice (normal timings) survive.
    auto e2 = timed(echo, 0, 350, -1, 0);
    CHECK(!cut_echo_tail(e2));
    CHECK(e2.size() == 33);
    // Near-verbatim echo (tiny, fleurs-de-01677): last word differs.
    auto e4 = timed("Heute sind Libellen die einzigen Insekten kann. Heute sind Libellen die einzigen Insekten können.",
                    0, 350, 7, 50);
    CHECK(cut_echo_tail(e4));
    CHECK(e4.size() == 7);
    // A short repeated phrase is never an echo.
    auto e3 = timed("I said yes and then I said yes", 0, 300, 6, 40);
    CHECK(!cut_echo_tail(e3));
    CHECK(e3.size() == 8);

    // Crammed low-confidence tail (small, fleurs-de-01820): dropped; the same
    // words with normal timings, or confident, stay.
    auto crammed = [&](int32_t tail_step, float tail_conf) {
        auto v = timed("ohne je zu müssen. und dann kommt es wieder", 0, 400, 4, tail_step);
        for (size_t i = 4; i < v.size(); ++i) v[i].conf = tail_conf;
        return v;
    };
    auto c1 = crammed(35, 0.1f);
    CHECK(cut_crammed_tail(c1));
    CHECK(join_words(c1) == "ohne je zu müssen.");
    auto c2 = crammed(300, 0.1f); // slow, mumbled speech
    CHECK(!cut_crammed_tail(c2));
    auto c3 = crammed(35, 0.9f);  // fast but confident
    CHECK(!cut_crammed_tail(c3));
}

} // namespace

// The CPU check that guards engine creation (no run-time SIMD dispatch).
void test_cpu_baseline() {
    // Any x86-64 CPU that runs these tests has SSE4.2; elsewhere nothing is needed.
    CHECK(missing_cpu_features("sse4").empty());
    // An unknown baseline never blocks the engine.
    CHECK(missing_cpu_features("nonsense").empty());
    CHECK(missing_cpu_features(nullptr).empty());
    // Each level needs everything the one below needs.
    const std::string avx = missing_cpu_features("avx"), avx2 = missing_cpu_features("avx2");
    CHECK(avx2.size() >= avx.size());
    if (!avx.empty()) CHECK(avx2.find("AVX") != std::string::npos);
}

// Default thread count: unchanged on a CPU with one kind of core; on a hybrid
// CPU the performance cores when they are at least half of what all cores
// would give (a thread on an efficiency core holds the others back).
void test_default_threads() {
    CHECK_EQ(default_compute_threads(8, 8, 8), 8);    // 8 cores, one kind
    CHECK_EQ(default_compute_threads(4, 4, 8), 4);
    CHECK_EQ(default_compute_threads(16, 16, 8), 8);  // capped
    CHECK_EQ(default_compute_threads(14, 6, 8), 6);   // 6P+8E laptop: P cores only
    CHECK_EQ(default_compute_threads(10, 2, 8), 8);   // 2P+8E: two threads would be slower than eight
    CHECK_EQ(default_compute_threads(8, 4, 8), 4);    // 4P+4E, Apple M1
    CHECK_EQ(default_compute_threads(12, 8, 8), 8);   // 8P+4E
    CHECK_EQ(default_compute_threads(24, 8, 8), 8);   // 8P+16E
    CHECK_EQ(default_compute_threads(0, 0, 8), 1);    // nothing detected
    CHECK_EQ(default_compute_threads(4, 9, 8), 4);    // more "fast" than physical: ignored
    const int phys = physical_cores(), perf = performance_cores();
    CHECK(phys >= 1 && perf >= 1 && perf <= phys);
    std::printf("cores: %d physical, %d performance -> %d compute threads by default\n", phys, perf,
                default_compute_threads(phys, perf, 8));
}

int main() {
    test_cpu_baseline();
    test_default_threads();
    test_resampler();
    test_energy_vad();
    test_level();
    test_text();
    test_stabilizer();
    test_guard();
    return t::finish("test_dsp");
}
