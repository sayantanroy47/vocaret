#include "stabilizer.h"

#include <algorithm>

namespace parlance {

std::vector<Word> align_after_stable(const std::vector<Word> &stable, const std::vector<Word> &hyp, bool *reliable,
                                     bool *exact_prefix) {
    *reliable = true;
    *exact_prefix = false;
    const size_t m = stable.size(), n = hyp.size();
    if (m == 0) {
        *exact_prefix = true;
        return hyp;
    }
    if (n >= m) {
        bool prefix = true;
        for (size_t i = 0; i < m && prefix; ++i) prefix = same_word(stable[i], hyp[i]);
        if (prefix) {
            *exact_prefix = true;
            return std::vector<Word>(hyp.begin() + static_cast<std::ptrdiff_t>(m), hyp.end());
        }
    }
    // Semi-global alignment: all of `stable` against a prefix of `hyp`.
    std::vector<int> prev(n + 1), cur(n + 1);
    for (size_t j = 0; j <= n; ++j) prev[j] = static_cast<int>(j);
    for (size_t i = 1; i <= m; ++i) {
        cur[0] = static_cast<int>(i);
        for (size_t j = 1; j <= n; ++j) {
            int sub = prev[j - 1] + (same_word(stable[i - 1], hyp[j - 1]) ? 0 : 1);
            int del = prev[j] + 1;     // stable word missing from hyp
            int ins = cur[j - 1] + 1;  // extra hyp word
            cur[j] = std::min(sub, std::min(del, ins));
        }
        std::swap(prev, cur);
    }
    size_t best_j = 0;
    int best = prev[0];
    for (size_t j = 1; j <= n; ++j) {
        if (prev[j] <= best) { // ties prefer consuming more of hyp
            best = prev[j];
            best_j = j;
        }
    }
    const int allowed = std::max(1, static_cast<int>(m * 34 / 100));
    *reliable = best <= allowed;
    return std::vector<Word>(hyp.begin() + static_cast<std::ptrdiff_t>(best_j), hyp.end());
}

bool stab_update_partial(StabState &st, const std::vector<Word> &hyp, bool allow_stabilize,
                         int32_t settle_before_ms) {
    bool reliable = false, exact = false;
    std::vector<Word> tail = align_after_stable(st.stable, hyp, &reliable, &exact);
    if (!reliable) return false;
    if (allow_stabilize && st.have_prev && !tail.empty()) {
        size_t n = 0;
        while (n < tail.size() && n < st.prev_tail.size() && same_word(tail[n], st.prev_tail[n])) {
            if (settle_before_ms >= 0 && tail[n].t1_ms > settle_before_ms) break;
            ++n;
        }
        // The last word of the newest hypothesis may still be growing
        // ("bro" -> "brown"); it is never settled by agreement alone.
        if (n >= tail.size()) n = tail.size() - 1;
        if (n > 0) {
            st.stable.insert(st.stable.end(), tail.begin(), tail.begin() + static_cast<std::ptrdiff_t>(n));
            tail.erase(tail.begin(), tail.begin() + static_cast<std::ptrdiff_t>(n));
        }
    }
    st.prev_tail = tail;
    st.tail = tail;
    st.have_prev = true;
    return true;
}

void stab_apply_final(StabState &st, const std::vector<Word> &hyp) {
    if (!hyp.empty()) {
        // The final decode re-transcribed the whole window with the most
        // context and the final-quality preset: it replaces stable + tail.
        st.stable.clear();
        st.tail = hyp;
    }
    st.prev_tail.clear();
    st.have_prev = false;
}

std::vector<Word> stab_words(const StabState &st) {
    std::vector<Word> all;
    all.reserve(st.committed.size() + st.stable.size() + st.tail.size());
    all.insert(all.end(), st.committed.begin(), st.committed.end());
    all.insert(all.end(), st.stable.begin(), st.stable.end());
    all.insert(all.end(), st.tail.begin(), st.tail.end());
    return all;
}

std::string stab_text(const StabState &st, uint32_t *stable_bytes) {
    std::vector<Word> all = stab_words(st);
    const size_t n_settled = st.committed.size() + st.stable.size();
    if (stable_bytes) *stable_bytes = static_cast<uint32_t>(join_words(all, 0, n_settled).size());
    return join_words(all);
}

void stab_commit(StabState &st, size_t n) {
    n = std::min(n, st.stable.size());
    st.committed.insert(st.committed.end(), st.stable.begin(), st.stable.begin() + static_cast<std::ptrdiff_t>(n));
    st.stable.erase(st.stable.begin(), st.stable.begin() + static_cast<std::ptrdiff_t>(n));
}

} // namespace parlance
