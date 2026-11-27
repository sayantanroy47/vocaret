#include "hallucinations.h"

#include <algorithm>
#include <cstring>
#include <sstream>

namespace parlance {

namespace {

struct Line {
    const char *text; // as Whisper emits it; normalised with normalize_text() at first use
    HallucinationTier tier;
};

// The one list of known Whisper hallucination lines. Strong = never dictated
// in practice (subtitle credits, channel boilerplate); Weak = common genuine
// dictation that Whisper also produces on silence/noise ("Thank you.").
const Line kLines[] = {
    // English, strong
    {"Thanks for watching!", HallucinationTier::Strong},
    {"Thank you for watching!", HallucinationTier::Strong},
    {"Thanks for watching and see you next time!", HallucinationTier::Strong},
    {"Thank you for watching and see you next time.", HallucinationTier::Strong},
    {"Thank you for watching. Please subscribe.", HallucinationTier::Strong},
    {"Please subscribe.", HallucinationTier::Strong},
    {"Please subscribe to my channel.", HallucinationTier::Strong},
    {"Please like and subscribe.", HallucinationTier::Strong},
    {"Like and subscribe.", HallucinationTier::Strong},
    {"Don't forget to like and subscribe!", HallucinationTier::Strong},
    {"Subscribe to my channel.", HallucinationTier::Strong},
    {"See you in the next video.", HallucinationTier::Strong},
    {"I'll see you in the next video.", HallucinationTier::Strong},
    {"Subtitles by the Amara.org community", HallucinationTier::Strong},
    {"Subtitles by Amara.org", HallucinationTier::Strong},
    {"Transcription by CastingWords", HallucinationTier::Strong},
    {"Transcribed by ESO", HallucinationTier::Strong},
    {"Thank you for listening.", HallucinationTier::Strong},
    // German, strong
    {"Untertitel der Amara.org-Community", HallucinationTier::Strong},
    {"Untertitel von der Amara.org-Community", HallucinationTier::Strong},
    {"Untertitel im Auftrag des ZDF, 2017", HallucinationTier::Strong},
    {"Untertitel im Auftrag des ZDF für funk, 2017", HallucinationTier::Strong},
    {"Untertitel im Auftrag des ZDF, 2018", HallucinationTier::Strong},
    {"Untertitel im Auftrag des ZDF, 2019", HallucinationTier::Strong},
    {"Untertitel im Auftrag des ZDF, 2020", HallucinationTier::Strong},
    {"Untertitel im Auftrag des ZDF, 2021", HallucinationTier::Strong},
    {"Untertitelung des ZDF, 2020", HallucinationTier::Strong},
    {"Untertitelung des ZDF, 2021", HallucinationTier::Strong},
    {"Untertitelung im Auftrag des ZDF, 2020", HallucinationTier::Strong},
    {"Untertitelung im Auftrag des ZDF, 2021", HallucinationTier::Strong},
    {"Untertitelung aufgrund der Amara.org-Community", HallucinationTier::Strong},
    {"Untertitel von Stephanie Geiges", HallucinationTier::Strong},
    {"Copyright WDR 2020", HallucinationTier::Strong},
    {"Copyright WDR 2021", HallucinationTier::Strong},
    {"SWR 2020", HallucinationTier::Strong},
    {"SWR 2021", HallucinationTier::Strong},
    {"Vielen Dank fürs Zuschauen.", HallucinationTier::Strong},
    {"Danke fürs Zuschauen.", HallucinationTier::Strong},
    {"Vielen Dank für Ihre Aufmerksamkeit.", HallucinationTier::Strong},
    {"Abonniert den Kanal!", HallucinationTier::Strong},
    {"Bis zum nächsten Mal.", HallucinationTier::Strong},
    {"Das war's für heute.", HallucinationTier::Strong},
    // English, weak
    {"Thank you.", HallucinationTier::Weak},
    {"Thank you very much.", HallucinationTier::Weak},
    {"Thank you so much.", HallucinationTier::Weak},
    {"Thanks.", HallucinationTier::Weak},
    {"You", HallucinationTier::Weak},
    {"Bye.", HallucinationTier::Weak},
    {"Bye-bye.", HallucinationTier::Weak},
    {"Bye bye.", HallucinationTier::Weak},
    {"Goodbye.", HallucinationTier::Weak},
    {"Oh.", HallucinationTier::Weak},
    {"Uh.", HallucinationTier::Weak},
    {"Um.", HallucinationTier::Weak},
    {"Hmm.", HallucinationTier::Weak},
    // German, weak
    {"Danke.", HallucinationTier::Weak},
    {"Vielen Dank.", HallucinationTier::Weak},
    {"Danke schön.", HallucinationTier::Weak},
    {"Dankeschön.", HallucinationTier::Weak},
    {"Tschüss.", HallucinationTier::Weak},
};

std::vector<std::string> tokens_of(const std::string &s) {
    std::vector<std::string> out;
    std::istringstream is(s);
    std::string t;
    while (is >> t) out.push_back(t);
    return out;
}

} // namespace

HallucinationTier classify_hallucination(const std::string &text) {
    const std::vector<std::string> words = tokens_of(normalize_text(text));
    if (words.empty()) return HallucinationTier::None;
    static const std::vector<std::pair<std::vector<std::string>, HallucinationTier>> lines = [] {
        std::vector<std::pair<std::vector<std::string>, HallucinationTier>> v;
        for (const auto &l : kLines) v.emplace_back(tokens_of(normalize_text(l.text)), l.tier);
        return v;
    }();
    // dp[i] = highest tier among the ways to explain words[0..i) as a
    // concatenation of known lines; -1 = impossible. Strong wins over weak.
    const size_t n = words.size();
    std::vector<int> dp(n + 1, -1);
    dp[0] = 0;
    for (size_t i = 0; i < n; ++i) {
        if (dp[i] < 0) continue;
        for (const auto &line : lines) {
            const auto &lw = line.first;
            if (i + lw.size() > n) continue;
            bool match = true;
            for (size_t k = 0; k < lw.size() && match; ++k) match = words[i + k] == lw[k];
            if (!match) continue;
            int tier = std::max(dp[i], static_cast<int>(line.second));
            int &slot = dp[i + lw.size()];
            if (slot < tier) slot = tier;
        }
    }
    if (dp[n] <= 0) return HallucinationTier::None;
    return static_cast<HallucinationTier>(dp[n]);
}

namespace {
constexpr size_t kEchoMinWords = 4;
constexpr double kEchoMinWordsPerSecond = 8.0; // fast speech is ~5-6
} // namespace

bool cut_echo_tail(std::vector<Word> &words) {
    const size_t n = words.size();
    for (size_t len = n / 2; len >= kEchoMinWords; --len) {
        const size_t tail = n - len;
        // Is words[tail, n) an earlier run words[i, i + len) with i + len <= tail?
        // The first word must match; a quarter of the rest may differ (the
        // re-read is not always letter-perfect: "... kann." / "... können.").
        bool found = false;
        for (size_t i = 0; i + len <= tail && !found; ++i) {
            if (words[tail].norm.empty() || words[i].norm != words[tail].norm) continue;
            size_t diff = 0;
            for (size_t k = 1; k < len && diff * 4 <= len; ++k)
                if (words[i + k].norm != words[tail + k].norm) ++diff;
            found = diff * 4 <= len;
        }
        if (!found) continue;
        const int32_t t0 = words[tail].t0_ms, t1 = words[n - 1].t1_ms;
        if (t0 < 0 || t1 < 0) return false; // no timings: cannot judge
        const double secs = std::max(1, t1 - t0) / 1000.0;
        if (double(len) / secs <= kEchoMinWordsPerSecond) return false; // spoken repeat
        words.resize(tail);
        return true;
    }
    return false;
}

bool cut_crammed_tail(std::vector<Word> &words) {
    constexpr float kLowConf = 0.5f;
    constexpr size_t kMinWords = 3;
    size_t k = words.size();
    while (k > 0 && words[k - 1].conf < kLowConf) --k;
    const size_t len = words.size() - k;
    if (len < kMinWords) return false;
    const int32_t t0 = words[k].t0_ms, t1 = words.back().t1_ms;
    if (t0 < 0 || t1 < 0) return false;
    const double secs = std::max(1, t1 - t0) / 1000.0;
    if (double(len) / secs <= kEchoMinWordsPerSecond) return false;
    words.resize(k);
    return true;
}

bool cut_repetition_loops(std::vector<Word> &words) {
    const size_t n = words.size();
    for (size_t i = 0; i < n; ++i) {
        for (size_t len = 1; len <= 24 && i + 2 * len <= n; ++len) {
            size_t reps = 1;
            while (i + (reps + 1) * len <= n) {
                bool same = true;
                for (size_t k = 0; k < len && same; ++k)
                    same = words[i + k].norm == words[i + reps * len + k].norm && !words[i + k].norm.empty();
                if (!same) break;
                ++reps;
            }
            // Short n-grams repeat in real speech ("no no no"); a verbatim
            // repeat of a sentence-length run is a decoder loop.
            const size_t threshold = len == 1 ? 5 : (len == 2 ? 4 : (len < 8 ? 3 : 2));
            if (reps >= threshold) {
                words.resize(i + len);
                return true;
            }
        }
    }
    return false;
}

} // namespace parlance
