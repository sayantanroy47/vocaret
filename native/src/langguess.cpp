#include "langguess.h"

#include <algorithm>
#include <cstring>

namespace parlance {

namespace {

struct FunctionWords {
    const char *lang;
    const char *words; // space separated, normalised (lower case, no punctuation)
};

// Frequent function words. A word listed for several languages counts
// 1/n for each of them.
const FunctionWords kLists[] = {
    {"en", "the and of to a in is that it for was on are with as be this by at from have not but or an they which "
           "you he she we has were can will there their been would what if my your i our these those when who also "
           "than then into about had could should some other more most after over such only its them out"},
    {"de", "der die das und ist nicht ein eine einen einem einer zu den dem des mit sich auf für von im auch es an "
           "als sind wird werden war wie oder aber noch nach bei ich du wir sie er dass kann können haben hat man so "
           "zum zur über nur diese dieser dieses wenn sehr schon mehr um durch ihre ihr sein seine in wurde wurden "
           "hatte hatten waren mehrere einige viele andere zwischen unter gegen ohne seit bis vor dann dort hier "
           "jetzt immer alle also"},
    {"fr", "le la les et des est une un du en que qui dans pour pas au sur avec ce il elle sont ne se plus par mais "
           "ou nous vous ils leur cette"},
    {"es", "el la los las y de que en un una es por con para se del al lo como más pero su sus son está fue también"},
    {"it", "il la che di e è un una per non con sono del della gli le si da nel alla anche come più ma"},
    {"nl", "de het een en van is dat niet te op voor met zijn er maar ook aan wordt die dit door naar bij heeft"},
};

float cue_weight(const std::string &w, const std::vector<std::string> &langs, const std::string &lang) {
    int n = 0;
    bool in_lang = false;
    for (const auto &l : kLists) {
        if (std::find(langs.begin(), langs.end(), l.lang) == langs.end()) continue;
        const char *p = l.words;
        const size_t len = w.size();
        bool found = false;
        while (*p) {
            const char *e = std::strchr(p, ' ');
            const size_t wl = e ? size_t(e - p) : std::strlen(p);
            if (wl == len && std::strncmp(p, w.data(), len) == 0) {
                found = true;
                break;
            }
            if (!e) break;
            p = e + 1;
        }
        if (found) {
            ++n;
            if (lang == l.lang) in_lang = true;
        }
    }
    return in_lang && n > 0 ? 1.0f / float(n) : 0.0f;
}

} // namespace

LanguageGuess guess_language(const std::vector<Word> &words, const std::vector<std::string> &allowed) {
    LanguageGuess g;
    if (allowed.empty()) return g; // nothing to choose from (found by the fuzzer: read past an empty score list)
    if (allowed.size() == 1) {
        g.decided = true;
        g.lang = allowed[0];
        g.confidence = 1.0f;
        return g;
    }
    std::vector<float> score(allowed.size(), 0.0f);
    for (const auto &w : words) {
        if (w.norm.empty()) continue;
        for (size_t i = 0; i < allowed.size(); ++i) score[i] += cue_weight(w.norm, allowed, allowed[i]);
        // German letters are a cue too (umlauts, sharp s).
        if (w.norm.find("\xC3\xA4") != std::string::npos || w.norm.find("\xC3\xB6") != std::string::npos ||
            w.norm.find("\xC3\xBC") != std::string::npos || w.norm.find("\xC3\x9F") != std::string::npos)
            for (size_t i = 0; i < allowed.size(); ++i)
                if (allowed[i] == "de") score[i] += 0.5f;
    }
    size_t best = 0, second = allowed.size() > 1 ? 1 : 0;
    for (size_t i = 0; i < allowed.size(); ++i)
        if (score[i] > score[best]) best = i;
    second = best == 0 ? (allowed.size() > 1 ? 1 : 0) : 0;
    for (size_t i = 0; i < allowed.size(); ++i)
        if (i != best && score[i] > score[second]) second = i;
    const float s1 = score[best], s2 = best == second ? 0.0f : score[second];
    if (s1 >= 2.0f && s1 >= 1.5f * s2 + 0.5f) {
        g.decided = true;
        g.lang = allowed[best];
        g.confidence = std::min(0.9f, std::max(0.5f, s1 / (s1 + s2 + 1.0f)));
    }
    return g;
}

} // namespace parlance
