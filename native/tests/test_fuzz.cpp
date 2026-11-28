// Randomised robustness tests ("the fuzzer"): seeded, deterministic, no
// framework and no model files. Each target feeds generated input to one part
// of the library and checks invariants that must hold for any input.
//
//   text        UTF-8 helpers, normalisation, word splitting on arbitrary bytes
//   cleanup     the cleanup rules on token streams built from cue words,
//               fillers, symbol words, commands, numbers and punctuation
//   vocabulary  vocabulary correction with odd terms ("C++", ".NET", empty)
//   stabiliser  partial-hypothesis sequences
//   guards      hallucination guard and language guess
//   resampler   any rate, any chunking
//   structs     every *_init_sized and every struct_size-checked call, with
//               sizes from 0 to twice the struct
//   sessions    random configurations and call sequences on the fake backend
//
// The default run takes a few seconds and is part of ctest. To search longer,
// or to replay a failure (the seed is printed with it):
//
//   PARLANCE_FUZZ_ITERS=200000 PARLANCE_FUZZ_SEED=7 tests/test_fuzz
//   PARLANCE_FUZZ_ONLY=cleanup tests/test_fuzz
//
// Run it under the sanitizers (tools/linux-check.sh asan) to turn memory
// errors into failures.
#include "test_util.h"

#include "cleanup.h"
#include "common.h"
#include "hallucinations.h"
#include "langguess.h"
#include "resampler.h"
#include "stabilizer.h"
#include "text.h"
#include "vocabfix.h"

#include <cstdint>

using namespace parlance;

namespace {

// ------------------------------------------------------------------ rng ----

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    uint64_t next() { // splitmix64
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint32_t below(uint32_t n) { return n ? static_cast<uint32_t>(next() % n) : 0; }
    uint32_t range(uint32_t lo, uint32_t hi) { return lo + below(hi - lo + 1); }
    bool chance(double p) { return double(next() >> 11) / double(1ull << 53) < p; }
    float unit() { return static_cast<float>(double(next() >> 11) / double(1ull << 53)); }
    template <typename T, size_t N>
    const T &pick(const T (&a)[N]) {
        return a[below(static_cast<uint32_t>(N))];
    }
};

uint64_t env_u64(const char *name, uint64_t def) {
    const char *e = std::getenv(name);
    if (!e || !*e) return def;
    return std::strtoull(e, nullptr, 10);
}

uint64_t g_seed = 1;
const char *g_target = "";
uint64_t g_iter = 0;

std::string show(const std::string &s) {
    std::string o;
    for (const unsigned char c : s) {
        if (c >= 0x20 && c < 0x7f && c != '\\') {
            o += static_cast<char>(c);
        } else {
            char b[8];
            std::snprintf(b, sizeof(b), "\\x%02x", c);
            o += b;
        }
    }
    return o;
}

// A failed invariant: says how to replay it.
#define FUZZ_CHECK(cond, input)                                                                        \
    do {                                                                                               \
        if (!(cond)) {                                                                                 \
            std::fprintf(stderr,                                                                       \
                         "%s:%d: fuzz[%s] iteration %llu, seed %llu: %s\n    input: %s\n", __FILE__,     \
                         __LINE__, g_target, static_cast<unsigned long long>(g_iter),                  \
                         static_cast<unsigned long long>(g_seed), #cond, show(input).c_str());         \
            ++t::failures();                                                                           \
        }                                                                                              \
    } while (0)

// ----------------------------------------------------------- generators ----

std::string random_bytes(Rng &r, size_t max_len) {
    std::string s(r.below(static_cast<uint32_t>(max_len) + 1), '\0');
    for (auto &c : s) c = static_cast<char>(r.below(256));
    return s;
}

// Code points that exercise the text code: ASCII, Latin-1 and Extended-A
// (case folding), Greek, Cyrillic, punctuation of several scripts, spaces of
// several widths, CJK, kana, Hangul, an astral emoji, combining marks.
uint32_t random_cp(Rng &r) {
    static const uint32_t odd[] = {0x20,   0x20,   0x20,   0x09,   0x0a,   0xa0,   0x2009, 0x3000, '.',    ',',
                                   '!',    '?',    ';',    ':',    '"',    '\'',   '(',    ')',    '-',    '_',
                                   '/',    '\\',   '+',    '#',    '@',    0xdf,   0xe4,   0xc4,   0xf6,   0xfc,
                                   0x130,  0x131,  0x17f,  0x3a3,  0x3c3,  0x3c2,  0x416,  0x436,  0x2014, 0x2026,
                                   0x201c, 0x201d, 0x2018, 0x2019, 0x3002, 0xff01, 0x4e2d, 0x6587, 0x3042, 0x30a2,
                                   0xd55c, 0x1f600, 0x301,  0x200b, 0xfeff, 0x2581, 0x0,    0x7f};
    switch (r.below(4)) {
    case 0: return 'a' + r.below(26);
    case 1: return r.chance(0.5) ? 'A' + r.below(26) : '0' + r.below(10);
    case 2: return r.pick(odd);
    default: {
        uint32_t cp = r.below(0x2ffff);
        if (cp >= 0xd800 && cp <= 0xdfff) cp = 0x4e00; // surrogates are not scalar values
        return cp;
    }
    }
}

std::string random_utf8(Rng &r, size_t max_cps) {
    std::string s;
    const size_t n = r.below(static_cast<uint32_t>(max_cps) + 1);
    for (size_t i = 0; i < n; ++i) {
        const uint32_t cp = random_cp(r);
        if (cp == 0) continue; // strings are NUL-terminated at the C boundary
        utf8_append(s, cp);
    }
    return s;
}

// Words the cleanup rules react to, in both languages, plus neutral ones.
const char *const kLexicon[] = {
    // correction cues
    "no", "wait", "sorry", "actually", "i", "mean", "meant", "scratch", "that", "correction", "oops", "rather", "or",
    "nein", "warte", "ich", "meine", "mein", "oder", "besser", "korrektur", "doch", "eigentlich", "lieber",
    // fillers
    "um", "uh", "uhm", "erm", "hm", "hmm", "mhm", "mm", "m", "er", "ähm", "äh", "öh", "ummm",
    // spoken symbols and punctuation
    "dot", "slash", "backslash", "dash", "minus", "underscore", "hyphen", "tilde", "comma", "period", "colon",
    "semicolon", "question", "mark", "exclamation", "point", "full", "stop", "komma", "punkt", "fragezeichen",
    // commands and formatting
    "new", "next", "line", "paragraph", "bullet", "replace", "with", "delete", "remove", "the", "last", "word",
    "sentence", "make", "it", "a", "list", "numbered", "bulleted", "send", "clear", "everything", "undo", "change",
    "to", "literally", "neue", "zeile", "neuer", "absatz", "ersetze", "durch", "abschicken", "lösche",
    // numbers
    "one", "two", "three", "thirty", "sixty", "hundred", "5", "60", "3.5", "percent", "eins", "zwei", "prozent",
    // ordinary words, names, identifiers
    "we", "should", "go", "is", "and", "then", "on", "at", "of", "in", "for", "Tom", "Jerry", "Redis", "Postgres",
    "Tuesday", "Wednesday", "useState", "kubectl", "payments", "service", "src", "app", "tsx", "env", "watch", "ls",
    "la", "npm", "test", "git", "commit", "der", "die", "das", "und", "Dienstag", "Mittwoch", "Straße", "naïve",
    "C++", "C#", ".NET", "Node.js", "中", "文", "東京", "한", "😀"};

const char *const kLeads[] = {"", "", "", "", "", "\"", "(", "'", "[", "\xe2\x80\x9c", "-", "..."};
const char *const kTrails[] = {"",  "",  "",  "",  ",", ",",  ".",  ".",    "?", "!",  ";",   ":",   "...", ",,",
                               "?!", ")", "\"", "'", "]", ").", "\xe2\x80\x9d", "\xe2\x80\xa6", ".\"", "-"};
const char *const kSeps[] = {" ", " ", " ", " ", " ", "", "\n", "  "};

std::string capitalised(std::string s) {
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 32);
    return s;
}

std::vector<Word> random_words(Rng &r, size_t max_n) {
    std::vector<Word> out;
    const size_t n = r.below(static_cast<uint32_t>(max_n) + 1);
    int32_t t = 0;
    for (size_t i = 0; i < n; ++i) {
        Word w;
        std::string core;
        const uint32_t kind = r.below(20);
        if (kind == 0) core = random_utf8(r, 6);           // anything
        else if (kind == 1) core = "";                     // punctuation only
        else if (kind == 2) core = std::string(r.range(1, 300), 'x'); // very long
        else core = r.pick(kLexicon);
        if (r.chance(0.2)) core = capitalised(core);
        w.text = std::string(r.pick(kLeads)) + core + r.pick(kTrails);
        // A word never contains whitespace and is never empty (split_words'
        // contract); the engine builds words from model tokens the same way.
        std::string clean;
        for (size_t p = 0; p < w.text.size();) {
            uint32_t cp;
            const size_t len = utf8_decode(w.text, p, &cp);
            if (!is_space_cp(cp)) clean.append(w.text, p, len);
            p += len;
        }
        w.text = clean.empty() ? "x" : clean;
        w.sep = i == 0 ? "" : r.pick(kSeps);
        if (r.chance(0.9)) {
            if (r.chance(0.15)) t += static_cast<int32_t>(r.range(250, 2000)); // a pause
            w.t0_ms = t;
            t += static_cast<int32_t>(r.range(0, 600));
            w.t1_ms = t;
        }
        if (r.chance(0.02)) w.t0_ms = static_cast<int32_t>(r.range(0, 100000)); // out of order
        w.conf = r.chance(0.1) ? (r.chance(0.5) ? -1.0f : 2.0f) : r.unit();
        w.seg = static_cast<int>(r.below(4));
        if (r.chance(0.08)) w.flags |= PARLANCE_WORD_FLAG_VOCABULARY;
        if (r.chance(0.05)) w.flags |= PARLANCE_WORD_FLAG_UNCERTAIN;
        out.push_back(std::move(w));
    }
    fill_norms(out);
    return out;
}

std::string describe(const std::vector<Word> &w) {
    std::string s;
    for (const auto &x : w) s += "[" + x.text + "]";
    return s;
}

// ---------------------------------------------------------------- text -----

void fuzz_text(Rng &r, uint64_t iters) {
    g_target = "text";
    for (g_iter = 0; g_iter < iters; ++g_iter) {
        // Arbitrary bytes: nothing may crash or read out of bounds.
        const std::string junk = random_bytes(r, 96);
        (void)utf8_valid(junk);
        (void)normalize_text(junk);
        std::vector<Word> jw = split_words(junk);
        fill_norms(jw);
        (void)join_words(jw);
        for (size_t i = 0; i < junk.size();) {
            uint32_t cp = 0;
            const size_t len = utf8_decode(junk, i, &cp);
            FUZZ_CHECK(len >= 1 && i + len <= junk.size(), junk);
            if (len == 0) break;
            i += len;
        }

        // Valid text.
        const std::string text = random_utf8(r, 60);
        FUZZ_CHECK(utf8_valid(text), text);
        const std::string norm = normalize_text(text);
        FUZZ_CHECK(utf8_valid(norm), text);
        FUZZ_CHECK(normalize_text(norm) == norm, text); // normalising is idempotent
        std::vector<Word> w = split_words(text);
        fill_norms(w);
        for (const auto &x : w) FUZZ_CHECK(!x.text.empty(), text);
        const std::string joined = join_words(w);
        FUZZ_CHECK(utf8_valid(joined), text);
        // Splitting what was joined gives the same words again.
        const std::vector<Word> again = split_words(joined);
        FUZZ_CHECK(again.size() == w.size(), text);
        // Joining a prefix yields a byte prefix of joining everything.
        if (!w.empty()) {
            const size_t k = r.below(static_cast<uint32_t>(w.size()) + 1);
            const std::string head = join_words(w, 0, k);
            FUZZ_CHECK(joined.compare(0, head.size(), head) == 0, text);
        }
    }
}

// -------------------------------------------------------------- cleanup ----

void fuzz_cleanup(Rng &r, uint64_t iters) {
    g_target = "cleanup";
    static const char *const langs[] = {"en", "de", "en", "de", "en-US", "de-AT", "fr", "", "zz", "EN"};
    for (g_iter = 0; g_iter < iters; ++g_iter) {
        const std::vector<Word> w = random_words(r, r.chance(0.1) ? 60 : 14);
        uint32_t mask = r.below(256);
        if (r.chance(0.3)) mask = kCleanDefault;
        if (r.chance(0.05)) mask = PARLANCE_CLEANUP_OFF;
        if (r.chance(0.05)) mask = static_cast<uint32_t>(r.next());
        const std::string lang = r.pick(langs);
        const std::string in = describe(w) + " mask=" + std::to_string(mask) + " lang=" + lang;

        const CleanupResult a = cleanup_words(w, mask, lang);
        // Every input word comes back in `all`; the removed ones are flagged.
        FUZZ_CHECK(a.all.size() == w.size(), in);
        size_t removed = 0;
        for (const auto &x : a.all)
            if (x.flags & PARLANCE_WORD_FLAG_REMOVED) ++removed;
        FUZZ_CHECK(removed + a.kept.size() == w.size(), in);
        const std::string text = join_words(a.kept);
        FUZZ_CHECK(utf8_valid(text), in);
        FUZZ_CHECK(utf8_valid(a.command_target) && utf8_valid(a.command_replacement) && utf8_valid(a.command_said), in);
        FUZZ_CHECK(a.command <= 64, in);
        for (const auto &x : a.kept) {
            FUZZ_CHECK(!(x.flags & PARLANCE_WORD_FLAG_REMOVED), in);
            FUZZ_CHECK(utf8_valid(x.original), in);
        }
        // No rule enabled: the text is untouched.
        if ((mask & 0xffu) == 0) FUZZ_CHECK(text == join_words(w), in);
        // Same input, same output.
        const CleanupResult b = cleanup_words(w, mask, lang);
        FUZZ_CHECK(join_words(b.kept) == text && b.command == a.command, in);
        // Cleaning the cleaned words again never crashes and keeps the count law.
        std::vector<Word> kept = a.kept;
        fill_norms(kept);
        const CleanupResult c = cleanup_words(kept, mask, lang);
        FUZZ_CHECK(c.all.size() == kept.size(), in);

        (void)starts_with_correction(w, lang);
        (void)cleanup_text(text, mask, lang);
    }
}

// ----------------------------------------------------------- vocabulary ----

void fuzz_vocabulary(Rng &r, uint64_t iters) {
    g_target = "vocabulary";
    static const char *const terms[] = {"Redis",   "Postgres", "kubectl",  "useState", "C++",      "C#",
                                        ".NET",    "Node.js",  "post gres", "a",        "Go",       "",
                                        "   ",     "...",      "(x)",      "Straße",   "naïve",    "東京",
                                        "x y z w", "the",      "is",       "😀",        "payments-service", "+"};
    for (g_iter = 0; g_iter < iters; ++g_iter) {
        std::vector<Word> w = random_words(r, 16);
        std::vector<std::string> vocab;
        const uint32_t nv = r.below(8);
        for (uint32_t i = 0; i < nv; ++i) {
            if (r.chance(0.15)) vocab.push_back(random_utf8(r, 12));
            else if (r.chance(0.05)) vocab.push_back(std::string(r.range(1, 400), 'k'));
            else vocab.push_back(r.pick(terms));
        }
        std::string in = describe(w) + " vocab=";
        for (const auto &v : vocab) in += "{" + v + "}";
        const size_t before = w.size();
        const int n = correct_vocabulary(w, vocab);
        FUZZ_CHECK(n >= 0 && static_cast<size_t>(n) <= before, in);
        FUZZ_CHECK(utf8_valid(join_words(w)), in);
        for (const auto &x : w) {
            FUZZ_CHECK(!x.text.empty(), in);
            FUZZ_CHECK(utf8_valid(x.original), in);
        }
        // A second pass finds nothing new to rewrite into a different text.
        std::vector<Word> again = w;
        (void)correct_vocabulary(again, vocab);
        FUZZ_CHECK(utf8_valid(join_words(again)), in);
    }
}

// ----------------------------------------------------------- stabiliser ----

void fuzz_stabilizer(Rng &r, uint64_t iters) {
    g_target = "stabiliser";
    for (g_iter = 0; g_iter < iters / 4 + 1; ++g_iter) {
        StabState st;
        std::vector<Word> base = random_words(r, 20);
        std::string in = describe(base);
        size_t stable_before = 0;
        const uint32_t rounds = r.range(1, 12);
        for (uint32_t k = 0; k < rounds; ++k) {
            // A hypothesis: a prefix of the base that mostly grows, with some
            // words changed, dropped or inserted.
            std::vector<Word> hyp;
            const size_t upto = std::min(base.size(), size_t(r.below(static_cast<uint32_t>(base.size()) + 1)));
            for (size_t i = 0; i < upto; ++i) {
                if (r.chance(0.05)) continue;
                hyp.push_back(base[i]);
                if (r.chance(0.07)) hyp.back().text += "x";
                if (r.chance(0.04)) hyp.push_back(base[r.below(static_cast<uint32_t>(base.size()))]);
            }
            fill_norms(hyp);
            const int32_t settle = r.chance(0.3) ? -1 : static_cast<int32_t>(r.below(8000));
            (void)stab_update_partial(st, hyp, r.chance(0.8), settle);
            // Settled words are never retracted by a partial.
            FUZZ_CHECK(st.stable.size() >= stable_before, in);
            stable_before = st.stable.size();
            uint32_t stable_bytes = 0;
            const std::string text = stab_text(st, &stable_bytes);
            FUZZ_CHECK(stable_bytes <= text.size(), in);
            FUZZ_CHECK(utf8_valid(text) && utf8_valid(text.substr(0, stable_bytes)), in);
            if (r.chance(0.1) && !st.stable.empty()) {
                stab_commit(st, r.below(static_cast<uint32_t>(st.stable.size()) + 1));
                stable_before = st.stable.size();
            }
        }
        std::vector<Word> fin = r.chance(0.3) ? std::vector<Word>() : base;
        stab_apply_final(st, fin);
        (void)stab_words(st);
        bool reliable = false, exact = false;
        (void)align_after_stable(base, fin, &reliable, &exact);
    }
}

// --------------------------------------------------------------- guards ----

void fuzz_guards(Rng &r, uint64_t iters) {
    g_target = "guards";
    static const std::vector<std::string> allowed[] = {{"en", "de"}, {"en"}, {"de", "en", "fr"}, {}, {"zz", ""}};
    for (g_iter = 0; g_iter < iters; ++g_iter) {
        const std::string text = r.chance(0.5) ? random_utf8(r, 80) : random_bytes(r, 80);
        (void)classify_hallucination(text);
        std::vector<Word> w = random_words(r, 40);
        if (r.chance(0.3) && !w.empty()) { // a loop, which the guard is for
            const std::vector<Word> unit(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(w.size(), 3)));
            for (int k = 0; k < 8; ++k) w.insert(w.end(), unit.begin(), unit.end());
        }
        const std::string in = describe(w);
        const size_t n = w.size();
        (void)cut_repetition_loops(w);
        FUZZ_CHECK(w.size() <= n, in);
        (void)cut_echo_tail(w);
        FUZZ_CHECK(w.size() <= n, in);
        (void)cut_crammed_tail(w);
        FUZZ_CHECK(w.size() <= n, in);
        const LanguageGuess g = guess_language(w, r.pick(allowed));
        FUZZ_CHECK(g.confidence >= 0.0f && g.confidence <= 1.0f, in);
    }
}

// ------------------------------------------------------------ resampler ----

void fuzz_resampler(Rng &r, uint64_t iters) {
    g_target = "resampler";
    static const int rates[] = {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 88200, 96000, 192000};
    for (g_iter = 0; g_iter < iters / 20 + 1; ++g_iter) {
        const int rate = r.chance(0.7) ? r.pick(rates) : static_cast<int>(r.range(8000, 192000));
        Resampler rs;
        rs.configure(rate, 16000);
        std::vector<float> out;
        uint64_t total_in = 0;
        const uint32_t chunks = r.range(1, 12);
        const std::string in = "rate=" + std::to_string(rate);
        for (uint32_t c = 0; c < chunks; ++c) {
            std::vector<float> x(r.chance(0.1) ? 0 : r.range(1, 6000));
            for (auto &v : x) v = r.unit() * 2.0f - 1.0f;
            if (r.chance(0.05)) std::fill(x.begin(), x.end(), 1.0f);
            if (r.chance(0.05)) std::fill(x.begin(), x.end(), 1e-39f); // denormals
            rs.process(x.data(), x.size(), out);
            total_in += x.size();
        }
        rs.flush(out);
        // The timeline is exact: 16 kHz samples for the input seen, give or take one.
        const double expect = double(total_in) * 16000.0 / double(rate);
        FUZZ_CHECK(std::fabs(double(out.size()) - expect) <= 2.0, in);
        bool sane = true;
        for (const float v : out) sane = sane && std::isfinite(v) && std::fabs(v) < 4.0f;
        FUZZ_CHECK(sane, in);
    }
}

// -------------------------------------------------------------- structs ----

// Calls `fn(buffer, struct_size)` on a buffer twice the struct's size filled
// with a pattern and returns false if anything at or past struct_size changed.
template <typename T, typename F>
bool writes_stay_inside(size_t struct_size, F &&fn) {
    unsigned char buf[2 * sizeof(T) + 16];
    std::memset(buf, 0xA5, sizeof(buf));
    fn(reinterpret_cast<T *>(buf), struct_size);
    for (size_t i = struct_size; i < sizeof(buf); ++i)
        if (buf[i] != 0xA5) return false;
    return true;
}

void fuzz_structs(Rng &r, uint64_t iters) {
    g_target = "structs";
    t::Engine eng(1, 1);
    eng.load("m", "fake:hello world");
    parlance_session_config sc = t::session_config();
    parlance_session *s = nullptr;
    REQUIRE(parlance_session_open(eng.e, &sc, &s) == PARLANCE_OK);

    for (g_iter = 0; g_iter < iters / 4 + 1; ++g_iter) {
        // *_init_sized writes at most struct_size bytes, for any size.
        {
            const size_t n = r.below(2 * sizeof(parlance_engine_config) + 1);
            FUZZ_CHECK(writes_stay_inside<parlance_engine_config>(n, [](parlance_engine_config *c, size_t z) {
                           parlance_engine_config_init_sized(c, z);
                       }),
                       "engine_config_init_sized " + std::to_string(n));
        }
        {
            const size_t n = r.below(2 * sizeof(parlance_model_config) + 1);
            FUZZ_CHECK(writes_stay_inside<parlance_model_config>(n, [](parlance_model_config *c, size_t z) {
                           parlance_model_config_init_sized(c, z);
                       }),
                       "model_config_init_sized " + std::to_string(n));
        }
        {
            const size_t n = r.below(2 * sizeof(parlance_context) + 1);
            FUZZ_CHECK(writes_stay_inside<parlance_context>(n, [](parlance_context *c, size_t z) {
                           parlance_context_init_sized(c, z);
                       }),
                       "context_init_sized " + std::to_string(n));
        }
        {
            const size_t n = r.below(2 * sizeof(parlance_session_config) + 1);
            FUZZ_CHECK(writes_stay_inside<parlance_session_config>(n, [](parlance_session_config *c, size_t z) {
                           parlance_session_config_init_sized(c, z);
                       }),
                       "session_config_init_sized " + std::to_string(n));
        }
        // Output structs: a size this library never released is refused and
        // nothing is written; a released size is filled up to that size only.
        {
            const size_t n = r.chance(0.3) ? sizeof(parlance_level) : r.below(2 * sizeof(parlance_level) + 1);
            parlance_status st = PARLANCE_OK;
            const bool inside = writes_stay_inside<parlance_level>(std::max<size_t>(n, 4), [&](parlance_level *l, size_t) {
                l->struct_size = static_cast<uint32_t>(n);
                st = parlance_session_get_level(s, l);
            });
            FUZZ_CHECK(inside, "get_level " + std::to_string(n));
            FUZZ_CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_INVALID_ARGUMENT, "get_level " + std::to_string(n));
            if (n == sizeof(parlance_level)) FUZZ_CHECK(st == PARLANCE_OK, "get_level full size");
        }
        {
            const size_t n = r.chance(0.3) ? sizeof(parlance_engine_stats) : r.below(2 * sizeof(parlance_engine_stats) + 1);
            parlance_status st = PARLANCE_OK;
            const bool inside =
                writes_stay_inside<parlance_engine_stats>(std::max<size_t>(n, 4), [&](parlance_engine_stats *x, size_t) {
                    x->struct_size = static_cast<uint32_t>(n);
                    st = parlance_engine_get_stats(eng.e, x);
                });
            FUZZ_CHECK(inside, "get_stats " + std::to_string(n));
            FUZZ_CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_INVALID_ARGUMENT, "get_stats " + std::to_string(n));
        }
        {
            const size_t n = r.chance(0.3) ? sizeof(parlance_model_info) : r.below(2 * sizeof(parlance_model_info) + 1);
            parlance_status st = PARLANCE_OK;
            const bool inside =
                writes_stay_inside<parlance_model_info>(std::max<size_t>(n, 4), [&](parlance_model_info *x, size_t) {
                    x->struct_size = static_cast<uint32_t>(n);
                    st = parlance_engine_get_model_info(eng.e, "m", x);
                });
            FUZZ_CHECK(inside, "get_model_info " + std::to_string(n));
            FUZZ_CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_INVALID_ARGUMENT, "get_model_info " + std::to_string(n));
        }
        // Input structs with a wrong size are refused, never read past.
        {
            unsigned char buf[2 * sizeof(parlance_engine_config)];
            std::memset(buf, 0, sizeof(buf));
            auto *c = reinterpret_cast<parlance_engine_config *>(buf);
            parlance_engine_config_init(c);
            c->max_parallel_decodes = 1;
            c->num_threads = 1;
            c->struct_size = static_cast<uint32_t>(r.below(2 * sizeof(parlance_engine_config) + 1));
            parlance_engine *e2 = nullptr;
            const parlance_status st = parlance_engine_create(c, &e2);
            FUZZ_CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_INVALID_ARGUMENT,
                       "engine_create struct_size " + std::to_string(c->struct_size));
            FUZZ_CHECK((st == PARLANCE_OK) == (e2 != nullptr), "engine_create out pointer");
            if (e2) parlance_engine_destroy(e2);
        }
        {
            unsigned char buf[2 * sizeof(parlance_session_config)];
            std::memset(buf, 0, sizeof(buf));
            auto *c = reinterpret_cast<parlance_session_config *>(buf);
            *c = t::session_config();
            c->struct_size = static_cast<uint32_t>(r.below(2 * sizeof(parlance_session_config) + 1));
            parlance_session *s2 = nullptr;
            const parlance_status st = parlance_session_open(eng.e, c, &s2);
            FUZZ_CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_INVALID_ARGUMENT || st == PARLANCE_ERR_INVALID_CONFIG,
                       "session_open struct_size " + std::to_string(c->struct_size));
            FUZZ_CHECK((st == PARLANCE_OK) == (s2 != nullptr), "session_open out pointer");
            if (s2) parlance_session_close(s2);
        }
    }
    parlance_session_close(s);
}

// ------------------------------------------------------------- sessions ----

bool known_status(parlance_status st) {
    switch (st) {
    case PARLANCE_OK:
    case PARLANCE_ERR_INVALID_ARGUMENT:
    case PARLANCE_ERR_INVALID_CONFIG:
    case PARLANCE_ERR_INVALID_STATE:
    case PARLANCE_ERR_UNSUPPORTED:
    case PARLANCE_ERR_MODEL_NOT_FOUND:
    case PARLANCE_ERR_MODEL_INVALID:
    case PARLANCE_ERR_MODEL_NOT_LOADED:
    case PARLANCE_ERR_MODEL_EXISTS:
    case PARLANCE_ERR_MODEL_IN_USE:
    case PARLANCE_ERR_OUT_OF_MEMORY:
    case PARLANCE_ERR_BUDGET_EXCEEDED:
    case PARLANCE_ERR_TOO_MANY_SESSIONS:
    case PARLANCE_ERR_OVERRUN:
    case PARLANCE_ERR_CANCELLED:
    case PARLANCE_ERR_SHUTDOWN:
    case PARLANCE_ERR_BACKEND:
    case PARLANCE_ERR_INTERNAL: return true;
    default: return false;
    }
}

// A value that is usually in range, sometimes the default, sometimes absurd.
uint32_t odd_u32(Rng &r, uint32_t lo, uint32_t hi) {
    switch (r.below(240)) {
    case 0: return lo ? lo - 1 : 0;
    case 1: return hi + 1;
    case 2: return 0xFFFFFFFFu;
    default: return r.chance(0.3) ? 0 : r.range(lo, hi);
    }
}

// Usually one of the first `valid` values, now and then one outside them.
int32_t odd_enum(Rng &r, int32_t valid) {
    return r.chance(0.012) ? static_cast<int32_t>(r.below(6)) - 2 + valid : static_cast<int32_t>(r.below(valid));
}

void fuzz_sessions(Rng &r, uint64_t iters) {
    g_target = "sessions";
    static const char *const specs[] = {"fake:", "fake:hello world", "fake:delay=3:the quick brown fox jumps",
                                        "fake:transducer=1:one two three", "fake:delay=1:um I I think no wait we go"};
    static const char *const good_langs[] = {"en", "de", "en,de", "de,en"};
    static const char *const langs[] = {"en,de,fr", "", " ", "zz", "en,,de", "english", "en,en", "\xff\xfe", "EN"};
    uint64_t opened = 0, events = 0, finals = 0;
    parlance_debug_counts before;
    parlance_debug_get_counts(&before);
    {
        parlance_engine_config ec;
        parlance_engine_config_init(&ec);
        ec.num_threads = 1;
        ec.max_parallel_decodes = 2;
        ec.max_sessions = 6;
        parlance_engine *e = nullptr;
        REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
        for (size_t i = 0; i < sizeof(specs) / sizeof(specs[0]); ++i) {
            parlance_model_config mc;
            parlance_model_config_init(&mc);
            const std::string id = "m" + std::to_string(i);
            mc.id = id.c_str();
            mc.path = specs[i];
            REQUIRE(parlance_engine_load_model(e, &mc) == PARLANCE_OK);
        }
        // Model ids and paths that must be refused, not crash.
        for (int k = 0; k < 40; ++k) {
            parlance_model_config mc;
            parlance_model_config_init(&mc);
            const std::string id = r.chance(0.5) ? random_utf8(r, 80) : random_bytes(r, 80);
            const std::string path = r.chance(0.5) ? "fake:" + random_utf8(r, 40) : random_bytes(r, 40);
            mc.id = r.chance(0.1) ? nullptr : id.c_str();
            mc.path = r.chance(0.1) ? nullptr : path.c_str();
            const parlance_status st = parlance_engine_load_model(e, &mc);
            FUZZ_CHECK(known_status(st), "load_model id=" + id + " path=" + path);
            if (st == PARLANCE_OK && mc.id) parlance_engine_unload_model(e, mc.id);
        }

        std::vector<parlance_session *> open;
        for (g_iter = 0; g_iter < iters / 50 + 1; ++g_iter) {
            parlance_session_config sc;
            parlance_session_config_init(&sc);
            const std::string model = "m" + std::to_string(r.chance(0.04) ? 5 : r.below(5)); // m5 does not exist
            const std::string lang = r.chance(0.97) ? r.pick(good_langs) : r.pick(langs);
            const std::string initial = r.chance(0.98) ? std::string(lang, 0, 2) : std::string(r.pick(langs));
            const std::string preceding = r.chance(0.98) ? random_utf8(r, 200) : random_bytes(r, 50);
            std::vector<std::string> vocab(r.chance(0.02) ? 1100 : r.below(6));
            for (auto &v : vocab) v = r.chance(0.995) ? std::string(r.pick(kLexicon)) : random_bytes(r, 30);
            std::vector<const char *> vp;
            for (const auto &v : vocab) vp.push_back(r.chance(0.005) ? nullptr : v.c_str());

            sc.model_id = model.c_str();
            sc.input_sample_rate = r.chance(0.7) ? 16000 : odd_u32(r, 8000, 192000);
            sc.languages = r.chance(0.03) ? nullptr : lang.c_str();
            sc.initial_language = r.chance(0.7) ? nullptr : initial.c_str();
            sc.partials = odd_enum(r, 2);
            sc.partial_interval_ms = odd_u32(r, 50, 5000);
            sc.endpoint_silence_ms = odd_u32(r, 100, 5000);
            sc.min_speech_ms = odd_u32(r, 20, 2000);
            sc.pre_roll_ms = odd_u32(r, 0, 2000);
            sc.max_utterance_ms = odd_u32(r, 2000, 28000);
            sc.vad_mode = odd_enum(r, 4);
            sc.vad_threshold = r.chance(0.6) ? 0.0f : (r.chance(0.98) ? 0.1f + r.unit() * 0.8f : r.unit() * 3.0f - 1.0f);
            sc.quality = odd_enum(r, 3);
            sc.word_details = static_cast<int32_t>(r.below(2));
            sc.suppress_hallucinations = static_cast<int32_t>(r.below(2));
            sc.max_buffered_audio_ms = odd_u32(r, 100, 60000);
            sc.overrun_policy = odd_enum(r, 2);
            sc.max_queued_events = odd_u32(r, 8, 256);
            sc.context.preceding_text = r.chance(0.5) ? nullptr : preceding.c_str();
            sc.context.vocabulary = vp.empty() ? nullptr : vp.data();
            sc.context.vocabulary_count = static_cast<uint32_t>(vp.size());
            sc.context.vocabulary_boost = r.chance(0.7) ? 0.0f : (r.chance(0.9) ? r.unit() * 4.0f : r.unit() * 40.0f - 20.0f);
            sc.partial_model_id = r.chance(0.85) ? nullptr : "m1";
            sc.commit_pause_ms = r.chance(0.6) ? 0 : odd_u32(r, 100, 3000);
            sc.commit_min_speech_ms = odd_u32(r, 500, 20000);
            sc.cleanup = r.chance(0.5) ? 0 : (r.chance(0.97) ? r.below(256) : static_cast<uint32_t>(r.next()));
            sc.endpoint_open_silence_ms = odd_u32(r, 100, 10000);

            parlance_session *s = nullptr;
            const parlance_status st = parlance_session_open(e, &sc, &s);
            FUZZ_CHECK(known_status(st), "session_open languages=" + lang + " model=" + model);
            FUZZ_CHECK((st == PARLANCE_OK) == (s != nullptr), "session_open out pointer");
            if (!s) {
                if (std::getenv("PARLANCE_FUZZ_VERBOSE"))
                    std::printf("     open refused: %s: %s\n", parlance_status_string(st), parlance_last_error_message());
                continue;
            }
            ++opened;
            // Checks one polled event and frees it; true when it ends the take.
            auto take_event = [&](parlance_event *ev) {
                ++events;
                if (ev->kind == PARLANCE_EVENT_FINAL) ++finals;
                FUZZ_CHECK(ev->kind >= PARLANCE_EVENT_SPEECH_START && ev->kind <= PARLANCE_EVENT_FLUSHED, "event kind");
                FUZZ_CHECK(ev->text && utf8_valid(ev->text, std::strlen(ev->text)), "event text");
                FUZZ_CHECK(ev->stable_bytes <= std::strlen(ev->text), "event stable_bytes");
                if (ev->kind == PARLANCE_EVENT_PARTIAL || ev->kind == PARLANCE_EVENT_FINAL) {
                    FUZZ_CHECK(ev->transcript && utf8_valid(ev->transcript, std::strlen(ev->transcript)), "event transcript");
                    FUZZ_CHECK(ev->transcript_stable_bytes <= std::strlen(ev->transcript), "transcript_stable_bytes");
                    FUZZ_CHECK(ev->verbatim_text != nullptr, "verbatim_text");
                }
                if (ev->words)
                    for (uint32_t i = 0; i < ev->word_count; ++i) FUZZ_CHECK(ev->words[i].text != nullptr, "word text");
                const bool end = ev->kind == PARLANCE_EVENT_FINISHED || ev->kind == PARLANCE_EVENT_CANCELLED;
                parlance_event_free(ev);
                return end;
            };

            const uint32_t ops = r.range(1, 25);
            std::vector<float> pcm;
            std::vector<int16_t> pcm16;
            for (uint32_t k = 0; k < ops; ++k) {
                parlance_status os = PARLANCE_OK;
                switch (r.below(14)) {
                case 13: os = parlance_session_flush(s); break; // answered by FLUSHED, or refused: never stuck
                case 12: { // a whole utterance: speech, then enough silence to end it, then listen
                    pcm = t::speechlike(0.6 + r.unit() * 0.9, static_cast<int>(sc.input_sample_rate ? sc.input_sample_rate : 16000));
                    const std::vector<float> quiet = t::silence(1.2, static_cast<int>(sc.input_sample_rate ? sc.input_sample_rate : 16000));
                    os = parlance_session_push_audio(s, pcm.data(), pcm.size());
                    if (os == PARLANCE_OK) os = parlance_session_push_audio(s, quiet.data(), quiet.size());
                    const double until = t::now_ms() + 250;
                    while (t::now_ms() < until) {
                        parlance_event *ev = nullptr;
                        if (parlance_session_poll(s, 20, &ev) != PARLANCE_OK) break;
                        if (ev) take_event(ev);
                    }
                    break;
                }
                case 0:
                case 1:
                case 2: { // speech-like audio, sometimes hostile samples
                    pcm = r.chance(0.7) ? t::speechlike(0.05 + r.unit() * 0.6) : t::silence(0.05 + r.unit() * 0.6);
                    if (r.chance(0.1))
                        for (auto &v : pcm) v = r.chance(0.5) ? std::nanf("") : HUGE_VALF;
                    os = parlance_session_push_audio(s, r.chance(0.02) ? nullptr : pcm.data(),
                                                     r.chance(0.05) ? 0 : pcm.size());
                    break;
                }
                case 3: {
                    pcm16.assign(r.below(9000), static_cast<int16_t>(r.below(65536)));
                    os = parlance_session_push_audio_i16(s, pcm16.data(), pcm16.size());
                    break;
                }
                case 4: {
                    parlance_event *ev = nullptr;
                    os = parlance_session_poll(s, r.chance(0.8) ? 0 : r.below(20), &ev);
                    if (ev) take_event(ev);
                    break;
                }
                case 5: os = parlance_session_finish(s); break;
                case 6: os = parlance_session_reset(s); break;
                case 7: os = parlance_session_cancel(s); break;
                case 8: {
                    parlance_context c;
                    parlance_context_init(&c);
                    c.preceding_text = r.chance(0.5) ? nullptr : preceding.c_str();
                    c.vocabulary = vp.empty() ? nullptr : vp.data();
                    c.vocabulary_count = static_cast<uint32_t>(vp.size());
                    c.vocabulary_boost = r.unit() * 30.0f - 10.0f;
                    os = parlance_session_set_context(s, r.chance(0.05) ? nullptr : &c);
                    break;
                }
                case 9: {
                    parlance_level lv;
                    std::memset(&lv, 0, sizeof(lv));
                    lv.struct_size = sizeof(lv);
                    os = parlance_session_get_level(s, &lv);
                    if (os == PARLANCE_OK) {
                        bool sane = std::isfinite(lv.rms) && std::isfinite(lv.peak) && lv.rms >= 0 && lv.rms <= 1.0001f &&
                                    lv.peak >= 0 && lv.peak <= 1.0001f;
                        for (const float b : lv.bands) sane = sane && std::isfinite(b) && b >= 0 && b <= 1.0001f;
                        FUZZ_CHECK(sane, "level values");
                    }
                    break;
                }
                case 10: os = parlance_session_set_notify(s, nullptr, nullptr); break;
                default: t::sleep_ms(static_cast<int>(r.below(4))); break;
                }
                FUZZ_CHECK(known_status(os), "session op returned an unknown status");
            }
            // Half the time, end the take properly: FINISHED must arrive.
            if (r.chance(0.5) && parlance_session_finish(s) == PARLANCE_OK) {
                const double until = t::now_ms() + 5000;
                bool ended = false;
                while (!ended && t::now_ms() < until) {
                    parlance_event *ev = nullptr;
                    if (parlance_session_poll(s, 50, &ev) != PARLANCE_OK) break;
                    if (ev) ended = take_event(ev);
                }
                FUZZ_CHECK(ended, "finish() did not lead to FINISHED within 5 s");
            }
            // Keep a few sessions open across iterations, close the rest.
            if (r.chance(0.3) && open.size() < 3) {
                open.push_back(s);
            } else {
                parlance_session_close(s);
            }
            if (!open.empty() && r.chance(0.3)) {
                parlance_session_close(open.back());
                open.pop_back();
            }
        }
        // Destroy with sessions still open (allowed), then close them.
        const bool destroy_first = r.chance(0.5);
        if (destroy_first) parlance_engine_destroy(e);
        for (parlance_session *s : open) {
            parlance_event *ev = nullptr;
            while (parlance_session_poll(s, 0, &ev) == PARLANCE_OK && ev) parlance_event_free(ev);
            parlance_session_close(s);
        }
        if (!destroy_first) parlance_engine_destroy(e);
        std::printf("     sessions: %llu of %llu configurations opened, %llu events polled (%llu finals)\n",
                    static_cast<unsigned long long>(opened), static_cast<unsigned long long>(iters / 50 + 1),
                    static_cast<unsigned long long>(events), static_cast<unsigned long long>(finals));
        // A generator that never produces a valid session tests nothing.
        g_iter = 0;
        FUZZ_CHECK(opened * 4 >= iters / 50 + 1, "too few valid configurations: " + std::to_string(opened));
    }
    // Nothing is left behind.
    parlance_debug_counts after;
    parlance_debug_get_counts(&after);
    g_iter = 0;
    FUZZ_CHECK(after.sessions == before.sessions, "live sessions " + std::to_string(after.sessions));
    FUZZ_CHECK(after.engines == before.engines, "live engines " + std::to_string(after.engines));
    FUZZ_CHECK(after.events == before.events, "live events " + std::to_string(after.events));
    FUZZ_CHECK(after.handles == before.handles, "live handles " + std::to_string(after.handles));
    FUZZ_CHECK(after.models == before.models, "live models " + std::to_string(after.models));
    FUZZ_CHECK(after.jobs == before.jobs, "live jobs " + std::to_string(after.jobs));
}

} // namespace

int main() {
    g_seed = env_u64("PARLANCE_FUZZ_SEED", 1);
    const uint64_t iters = std::max<uint64_t>(1, env_u64("PARLANCE_FUZZ_ITERS", 2500));
    const char *only_env = std::getenv("PARLANCE_FUZZ_ONLY");
    const std::string only = only_env ? only_env : "";
    struct Target {
        const char *name;
        void (*fn)(Rng &, uint64_t);
    };
    const Target targets[] = {{"text", fuzz_text},           {"cleanup", fuzz_cleanup},     {"vocabulary", fuzz_vocabulary},
                              {"stabiliser", fuzz_stabilizer}, {"guards", fuzz_guards},       {"resampler", fuzz_resampler},
                              {"structs", fuzz_structs},     {"sessions", fuzz_sessions}};
    uint64_t salt = 0;
    for (const Target &tg : targets) {
        ++salt;
        if (!only.empty() && only != tg.name) continue;
        Rng r(g_seed * 0x100000001B3ull + salt); // each target has its own stream
        const double t0 = t::now_ms();
        const int before = t::failures();
        tg.fn(r, iters);
        std::printf("fuzz %-10s seed %llu, %llu iterations: %s (%.0f ms)\n", tg.name,
                    static_cast<unsigned long long>(g_seed), static_cast<unsigned long long>(iters),
                    t::failures() == before ? "ok" : "FAILED", t::now_ms() - t0);
        if (t::failures() > 40) break; // one bug can fail every iteration
    }
    return t::finish("test_fuzz");
}
