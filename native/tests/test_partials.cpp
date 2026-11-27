// Partials: stable prefix monotonic, sequence strictly increasing, at most
// one undelivered partial, coalescing, commit trimming.
#include "test_util.h"

namespace {

struct PacedResult {
    std::vector<t::Ev> evs;
};

// Pushes `a` at `speed` x real time while polling.
std::vector<t::Ev> paced(parlance_session *s, const std::vector<float> &a, double speed, size_t chunk = 800) {
    std::vector<t::Ev> evs;
    const double t0 = t::now_ms();
    for (size_t p = 0; p < a.size(); p += chunk) {
        const size_t n = std::min(chunk, a.size() - p);
        const double due = t0 + 1000.0 * double(p + n) / 16000.0 / speed;
        while (true) {
            const double w = due - t::now_ms();
            if (w <= 0) break;
            parlance_event *e = nullptr;
            if (parlance_session_poll(s, uint32_t(std::ceil(w)), &e) == PARLANCE_OK && e) evs.push_back(t::take(e));
        }
        while (parlance_session_push_audio(s, a.data() + p, n) == PARLANCE_ERR_OVERRUN) t::sleep_ms(1);
    }
    parlance_session_finish(s);
    auto rest = t::poll_until(s, [](const t::Ev &e) { return e.kind == PARLANCE_EVENT_FINISHED; }, 30000);
    evs.insert(evs.end(), rest.begin(), rest.end());
    return evs;
}

void check_partials(const std::vector<t::Ev> &evs, int *n_partials) {
    *n_partials = 0;
    std::string prev_text;
    uint32_t prev_stable = 0, prev_utt = 0;
    for (size_t i = 0; i < evs.size(); ++i) {
        const auto &e = evs[i];
        if (i) CHECK(e.seq > evs[i - 1].seq);
        if (e.kind != PARLANCE_EVENT_PARTIAL) continue;
        ++*n_partials;
        CHECK(e.stable <= e.text.size());
        CHECK(!e.text.empty() && e.text.front() != ' ' && e.text.back() != ' ');
        if (e.utt == prev_utt) {
            // The settled prefix never changes and never shrinks.
            CHECK(e.stable >= prev_stable);
            CHECK(e.text.compare(0, prev_stable, prev_text, 0, prev_stable) == 0);
        }
        prev_text = e.text;
        prev_stable = e.stable;
        prev_utt = e.utt;
    }
}

void test_tone_partials() {
    // The Rust crate's expectation: >= 1 PARTIAL with partial_interval_ms = 100
    // on a few seconds of 220 Hz tone.
    t::Engine eng;
    eng.load("m", "fake:delay=20");
    parlance_session_config c = t::session_config();
    c.partial_interval_ms = 100;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(4.0, 220.0);
    t::append(a, t::silence(1.0));
    auto evs = paced(s, a, 2.0);
    int n = 0;
    check_partials(evs, &n);
    std::printf("tone: %d partials\n", n);
    CHECK(n >= 3);
    // Stable text is reached and the FINAL comes after the partials.
    bool saw_stable = false;
    size_t last_partial = 0, final_at = 0;
    for (size_t i = 0; i < evs.size(); ++i) {
        if (evs[i].kind == PARLANCE_EVENT_PARTIAL) {
            last_partial = i;
            saw_stable = saw_stable || evs[i].stable > 0;
        }
        if (evs[i].kind == PARLANCE_EVENT_FINAL) final_at = i;
    }
    CHECK(saw_stable);
    CHECK(final_at > last_partial);
    parlance_session_close(s);
}

void test_coalescing() {
    // Slow partial decodes and a short interval: newer audio supersedes
    // pending partials, which are counted as skipped.
    t::Engine eng;
    eng.load("m", "fake:delay=400");
    parlance_session_config c = t::session_config();
    c.partial_interval_ms = 50;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(6.0);
    t::append(a, t::silence(1.0));
    auto evs = paced(s, a, 1.5);
    int n = 0;
    check_partials(evs, &n);
    parlance_engine_stats st;
    st.struct_size = sizeof(st);
    CHECK_ST(parlance_engine_get_stats(eng.e, &st), PARLANCE_OK);
    std::printf("coalescing: %d partials, %llu decodes, %llu skipped\n", n,
                static_cast<unsigned long long>(st.decodes_total),
                static_cast<unsigned long long>(st.partial_decodes_skipped));
    CHECK(st.partial_decodes_skipped > 0);
    CHECK(n >= 2);
    // Throttle: partial decodes never ran back-to-back faster than the
    // decode time allows (one in flight per session).
    CHECK(st.decodes_total < 7000 / 400 + 4);
    parlance_session_close(s);
}

void test_one_undelivered_partial() {
    // Do not poll while partials are produced: only one PARTIAL may wait.
    t::Engine eng;
    eng.load("m", "fake:delay=10");
    parlance_session_config c = t::session_config();
    c.partial_interval_ms = 50;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(3.0);
    const double t0 = t::now_ms();
    for (size_t p = 0; p < a.size(); p += 800) {
        parlance_session_push_audio(s, a.data() + p, std::min<size_t>(800, a.size() - p));
        const double due = t0 + 1000.0 * double(p + 800) / 16000.0;
        while (t::now_ms() < due) t::sleep_ms(2);
    }
    t::sleep_ms(200);
    std::vector<t::Ev> evs;
    parlance_event *e = nullptr;
    while (parlance_session_poll(s, 0, &e) == PARLANCE_OK && e) evs.push_back(t::take(e));
    int partials = 0;
    for (const auto &x : evs)
        if (x.kind == PARLANCE_EVENT_PARTIAL) ++partials;
    CHECK_EQ(partials, 1);
    for (size_t i = 1; i < evs.size(); ++i) CHECK(evs[i].seq > evs[i - 1].seq);
    parlance_session_close(s);
}

void test_commit_trimming() {
    // One long utterance (pauses shorter than the endpoint and than
    // commit_pause_ms) with sentence boundaries in the script: the trailing
    // silence commits the phrase before the endpoint (a pause commit), so the
    // FINAL is committed text + an empty last phrase. It must still be
    // complete, in order, and a single FINAL.
    // A script that never repeats within the utterance (a repeating one would
    // rightly be cut by the repetition-loop guard).
    std::string spec = "fake:delay=30:";
    std::vector<std::string> script;
    for (int i = 1; i <= 96; ++i) {
        script.push_back("w" + std::to_string(i) + (i % 4 == 0 ? "." : ""));
        spec += script.back() + " ";
    }
    t::Engine eng;
    eng.load("m", spec.c_str());
    parlance_session_config c = t::session_config();
    c.partial_interval_ms = 150;
    c.max_utterance_ms = 28000;
    c.endpoint_silence_ms = 1500;
    c.commit_pause_ms = 300; // phrase commits are opt-in
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a;
    // 1 s of sound per "sentence" of 4 words, then a 250 ms pause.
    for (int i = 0; i < 18; ++i) {
        t::append(a, t::tone(0.75, 220.0));
        t::append(a, t::silence(0.25));
    }
    t::append(a, t::silence(2.0));
    const int64_t commits_before = t::counts().commits;
    auto evs = paced(s, a, 3.0);
    int n = 0;
    check_partials(evs, &n);
    const int64_t commits = t::counts().commits - commits_before;
    std::printf("commit trimming: %d partials, %lld commits\n", n, static_cast<long long>(commits));
    CHECK(commits >= 1);
    std::string final_text;
    int finals = 0;
    for (const auto &x : evs)
        if (x.kind == PARLANCE_EVENT_FINAL) {
            final_text = x.text;
            ++finals;
        }
    CHECK_EQ(finals, 1);
    // Words are the script in order, never duplicated across the commit seam.
    std::vector<std::string> words;
    size_t p = 0;
    while (p < final_text.size()) {
        size_t q = final_text.find(' ', p);
        if (q == std::string::npos) q = final_text.size();
        words.push_back(final_text.substr(p, q - p));
        p = q + 1;
    }
    CHECK(words.size() >= 60);
    bool in_order = true;
    for (size_t i = 0; i < words.size(); ++i) in_order = in_order && i < script.size() && words[i] == script[i];
    if (!in_order) std::fprintf(stderr, "final: %s\n", final_text.c_str());
    CHECK(in_order);
    parlance_session_close(s);
}

void test_languages() {
    // Several allowed languages: detection is restricted to the allow-list,
    // the event reports it, and nothing settles before the language is known.
    t::Engine eng;
    eng.load("m", "fake:delay=10:lang=de:langp=0.9");
    parlance_session_config c = t::session_config();
    c.languages = "en,de";
    c.partial_interval_ms = 100;
    parlance_session *s = t::open(eng.e, c);
    std::vector<float> a = t::tone(3.0);
    t::append(a, t::silence(1.0));
    auto evs = paced(s, a, 2.0);
    bool final_de = false;
    for (const auto &x : evs) {
        if (x.kind == PARLANCE_EVENT_PARTIAL && x.stable > 0) CHECK(x.language == "de");
        if (x.kind == PARLANCE_EVENT_FINAL) final_de = x.language == "de";
    }
    CHECK(final_de);
    parlance_session_close(s);
    // Pinned language: no detection, reported as pinned.
    c.languages = "fr";
    s = t::open(eng.e, c);
    evs = paced(s, a, 4.0);
    for (const auto &x : evs)
        if (x.kind == PARLANCE_EVENT_FINAL) CHECK(x.language == "fr");
    parlance_session_close(s);
}

} // namespace

int main() {
    test_tone_partials();
    test_coalescing();
    test_one_undelivered_partial();
    test_commit_trimming();
    test_languages();
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.events, 0);
    return t::finish("test_partials");
}
