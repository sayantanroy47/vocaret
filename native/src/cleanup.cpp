#include "cleanup.h"

#include "parlance.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace parlance {

namespace {

constexpr uint32_t kRemovedFlag = PARLANCE_WORD_FLAG_REMOVED;
constexpr uint32_t kVocabFlag = PARLANCE_WORD_FLAG_VOCABULARY;

// A gap this long between two copies of an ambiguous double ("die die",
// "that that") marks a hesitation, i.e. a stutter.
constexpr int32_t kStutterGapMs = 150;
constexpr float kStutterLowConf = 0.6f;

struct Tok {
    Word w;
    bool removed = false;
    std::string lead, core, trail; // punctuation before / the word / punctuation after
    std::string norm;
};

bool is_lead_punct_byte(const std::string &s, size_t i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    return c == '"' || c == '\'' || c == '(' || c == '[' || c == '{';
}
bool is_trail_punct(char c) {
    return c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':' || c == ')' || c == ']' ||
           c == '}' || c == '"' || c == '\'';
}
bool is_sentence_end(const std::string &trail) { return trail.find_first_of(".!?") != std::string::npos; }

void split_tok(Tok &t) {
    const std::string &s = t.w.text;
    size_t b = 0, e = s.size();
    while (b < e && is_lead_punct_byte(s, b)) ++b;
    while (e > b && is_trail_punct(s[e - 1])) --e;
    t.lead = s.substr(0, b);
    t.core = s.substr(b, e - b);
    t.trail = s.substr(e);
    t.norm = normalize_text(t.core);
}
void rebuild(Tok &t) { t.w.text = t.lead + t.core + t.trail; }

// "ummm" -> "um", "hmmm" -> "hm": hesitations are spelled with any length.
std::string squeeze(const std::string &s) {
    std::string out;
    for (char c : s)
        if (out.empty() || out.back() != c) out += c;
    return out;
}

bool is_filler(const std::string &norm, const std::string &lang) {
    if (norm.empty()) return false;
    static const std::set<std::string> any = {"uh", "uhm", "erm", "hm", "mhm", "m", "ähm", "äh", "öh", "öhm", "öm",
                                              "äm", "ehm"};
    const std::string q = squeeze(norm);
    if (any.count(q)) return true;
    if (lang == "en") return q == "um" || q == "er" || q == "umh";
    return false; // German "um" (preposition) and "er" (he) are words
}

// Doubles that are meant (kept as said).
bool intentional_double(const std::string &n, const std::string &lang) {
    static const std::set<std::string> en = {"very", "really", "so", "bye", "no", "yes", "ha", "haha", "now",
                                             "well", "go", "come", "please", "more", "again", "many", "much",
                                             "far", "long", "over", "round", "on", "out", "by", "tut", "knock",
                                             "chop", "hush", "night", "ok", "okay", "yeah", "oh", "wow", "boo"};
    static const std::set<std::string> de = {"nein", "ja", "so", "sehr", "gut", "na", "tschüss", "hallo", "nun",
                                             "komm", "los", "schnell", "bitte", "danke", "oh", "ach", "mehr",
                                             "immer", "weiter", "okay", "ok", "genau", "doch", "hoch", "hin"};
    if (lang == "de") return de.count(n) > 0;
    if (lang == "en") return en.count(n) > 0;
    return en.count(n) > 0 || de.count(n) > 0;
}

// Doubles that can be grammatical ("what it is is", "had had", "Die Frau, die
// die Tür ..."): removed only with evidence of a hesitation.
bool ambiguous_double(const std::string &n, const std::string &lang) {
    static const std::set<std::string> en = {"that", "had", "is", "do", "was", "it", "in", "you"};
    static const std::set<std::string> de = {"der", "die", "das", "den", "dem", "des", "sie", "er", "es",
                                             "was", "wer", "wie"};
    if (lang == "de") return de.count(n) > 0;
    if (lang == "en") return en.count(n) > 0;
    return en.count(n) > 0 || de.count(n) > 0;
}

// Words after which a comma cannot be grammatical: a comma there was the
// model marking the filler's pause ("the build is, uh, broken").
bool no_comma_after(const std::string &n, const std::string &lang) {
    static const std::set<std::string> en = {
        "the", "a", "an", "to", "of", "in", "on", "at", "for", "with", "from", "by", "is", "are", "was", "were",
        "be", "been", "am", "have", "has", "had", "will", "would", "can", "could", "should", "must", "do", "does",
        "did", "my", "your", "our", "their", "his", "her", "its", "this", "that", "these", "those", "and", "or",
        "i", "we", "you", "they", "he", "she", "it", "about", "into", "than", "very", "more", "some", "any"};
    static const std::set<std::string> de = {
        "der", "die", "das", "den", "dem", "des", "ein", "eine", "einen", "einem", "einer", "um", "zu", "mit",
        "für", "von", "in", "im", "an", "am", "auf", "bei", "nach", "aus", "über", "unter", "vor", "durch",
        "gegen", "ohne", "zum", "zur", "und", "oder", "ist", "sind", "war", "waren", "bin", "habe", "hat",
        "haben", "hatte", "wird", "werden", "kann", "können", "muss", "müssen", "soll", "sollte", "sollten",
        "möchte", "will", "ich", "du", "er", "sie", "es", "wir", "ihr", "mein", "meine", "dein", "sein", "seine",
        "unser", "unsere",
        "sehr", "noch", "schon", "nicht", "kein", "keine"};
    if (lang == "de") return de.count(n) > 0;
    return en.count(n) > 0;
}
// English discourse words keep their comma ("So, um, I think" -> "So, I think").
bool discourse(const std::string &n) {
    static const std::set<std::string> s = {"so", "well", "yes", "no", "yeah", "okay", "ok", "now", "right",
                                            "but", "oh", "ah", "hey", "hi", "please", "sorry", "actually",
                                            "anyway", "however", "first", "second", "also", "then"};
    return s.count(n) > 0;
}

void capitalize(std::string &s) {
    if (s.empty()) return;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    if (c >= 'a' && c <= 'z') {
        s[0] = static_cast<char>(c - 32);
    } else if (c == 0xC3 && s.size() >= 2) {
        const unsigned char d = static_cast<unsigned char>(s[1]);
        if (d >= 0xA0 && d <= 0xBE && d != 0xB7) s[1] = static_cast<char>(d - 0x20); // à..þ -> À..Þ
    }
}
bool is_capitalized(const std::string &s) {
    if (s.empty()) return false;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    if (c >= 'A' && c <= 'Z') return true;
    if (c == 0xC3 && s.size() >= 2) {
        const unsigned char d = static_cast<unsigned char>(s[1]);
        return d >= 0x80 && d <= 0x9E && d != 0x97;
    }
    return false;
}

// The strongest of a run of punctuation marks (". ," -> ".").
std::string merge_trail(const std::string &a, const std::string &b) {
    auto rank = [](const std::string &t) {
        if (t.find_first_of("?!") != std::string::npos) return 4;
        if (t.find('.') != std::string::npos) return 3;
        if (t.find(';') != std::string::npos || t.find(':') != std::string::npos) return 2;
        if (t.find(',') != std::string::npos) return 1;
        return 0;
    };
    // Closing quotes/brackets survive.
    std::string closers;
    for (char c : a + b)
        if (c == ')' || c == ']' || c == '}' || c == '"' || c == '\'') closers += c;
    auto marks = [](const std::string &t) {
        std::string m;
        for (char c : t)
            if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' || c == ':') m += c;
        return m;
    };
    const std::string ma = marks(a), mb = marks(b);
    const std::string best = rank(mb) >= rank(ma) ? mb : ma;
    return (best == "..." ? best : (best.size() > 1 && best != "?!" && best != "!?" ? best.substr(0, 1) : best)) +
           closers;
}

int prev_kept(const std::vector<Tok> &t, int i) {
    for (int j = i - 1; j >= 0; --j)
        if (!t[static_cast<size_t>(j)].removed) return j;
    return -1;
}
int next_kept(const std::vector<Tok> &t, int i) {
    for (int j = i + 1; j < static_cast<int>(t.size()); ++j)
        if (!t[static_cast<size_t>(j)].removed) return j;
    return -1;
}

// Removes token i; its sentence-ending punctuation moves to the previous kept
// word (replacing a comma there), a leading quote moves to the next one.
void remove_tok(std::vector<Tok> &t, int i, bool drop_prev_comma) {
    Tok &x = t[static_cast<size_t>(i)];
    x.removed = true;
    const int p = prev_kept(t, i);
    if (p >= 0) {
        Tok &pv = t[static_cast<size_t>(p)];
        if (is_sentence_end(x.trail)) {
            pv.trail = merge_trail(pv.trail, x.trail);
        } else if (drop_prev_comma && pv.trail == ",") {
            pv.trail.clear();
        }
    }
    if (!x.lead.empty()) {
        const int n = next_kept(t, i);
        if (n >= 0) t[static_cast<size_t>(n)].lead = x.lead + t[static_cast<size_t>(n)].lead;
    }
}

bool sentence_start(const std::vector<Tok> &t, int i) {
    const int p = prev_kept(t, i);
    return p < 0 || is_sentence_end(t[static_cast<size_t>(p)].trail);
}

// --------------------------------------------------------------- rules ----

void rule_fillers(std::vector<Tok> &t, const std::string &lang) {
    for (int i = 0; i < static_cast<int>(t.size()); ++i) {
        Tok &x = t[static_cast<size_t>(i)];
        if (x.removed || (x.w.flags & kVocabFlag) || !is_filler(x.norm, lang)) continue;
        // "UM", "ER" in capitals are acronyms, not hesitations.
        const std::string q = squeeze(x.norm);
        if ((q == "um" || q == "er") && x.core.size() >= 2 && is_capitalized(x.core) &&
            is_capitalized(x.core.substr(1)))
            continue;
        // The comma before a removed filler goes when it cannot be
        // grammatical there; English also drops it after any word that is
        // not introducing the sentence. German keeps it otherwise (commas
        // before clauses are mandatory there).
        const int p = prev_kept(t, i);
        bool drop_comma = false;
        if (p >= 0 && t[static_cast<size_t>(p)].trail == ",") {
            const std::string &pn = t[static_cast<size_t>(p)].norm;
            drop_comma = no_comma_after(pn, lang) || (lang == "en" && !discourse(pn) && !sentence_start(t, p));
        }
        remove_tok(t, i, drop_comma);
    }
}

// Removes the first copy of adjacent repeated n-grams (n = 4 .. 1).
void rule_repeats(std::vector<Tok> &t, const std::string &lang) {
    bool again = true;
    while (again) {
        again = false;
        std::vector<int> k; // kept indices
        for (int i = 0; i < static_cast<int>(t.size()); ++i)
            if (!t[static_cast<size_t>(i)].removed) k.push_back(i);
        for (int n = 4; n >= 1 && !again; --n) {
            for (int a = 0; a + 2 * n <= static_cast<int>(k.size()) && !again; ++a) {
                bool eq = true;
                for (int j = 0; j < n && eq; ++j) {
                    const Tok &x = t[static_cast<size_t>(k[static_cast<size_t>(a + j)])];
                    const Tok &y = t[static_cast<size_t>(k[static_cast<size_t>(a + n + j)])];
                    eq = !x.norm.empty() && x.norm == y.norm && !(x.w.flags & kVocabFlag);
                    // Inside the first copy only commas may separate words.
                    if (eq && j + 1 < n && is_sentence_end(x.trail)) eq = false;
                }
                if (!eq) continue;
                const Tok &last_a = t[static_cast<size_t>(k[static_cast<size_t>(a + n - 1)])];
                if (is_sentence_end(last_a.trail)) continue; // "No. No." is said twice on purpose
                const Tok &first_a = t[static_cast<size_t>(k[static_cast<size_t>(a)])];
                const Tok &first_b = t[static_cast<size_t>(k[static_cast<size_t>(a + n)])];
                if (n == 1) {
                    const std::string &w = first_a.norm;
                    if (intentional_double(w, lang)) continue;
                    if (!last_a.trail.empty()) continue; // "die, die" / "ist, ist": keep when unsure
                    if (ambiguous_double(w, lang)) {
                        const bool gap = first_a.w.t1_ms >= 0 && first_b.w.t0_ms >= 0 &&
                                         first_b.w.t0_ms - first_a.w.t1_ms >= kStutterGapMs;
                        const bool weak = first_a.w.conf < kStutterLowConf;
                        const bool at_start = sentence_start(t, k[static_cast<size_t>(a)]);
                        if (!gap && !weak && !at_start) continue;
                    }
                }
                const bool cap = is_capitalized(first_a.core) && sentence_start(t, k[static_cast<size_t>(a)]);
                for (int j = 0; j < n; ++j) {
                    Tok &x = t[static_cast<size_t>(k[static_cast<size_t>(a + j)])];
                    x.removed = true;
                    if (!x.lead.empty()) {
                        Tok &y = t[static_cast<size_t>(k[static_cast<size_t>(a + n)])];
                        y.lead = x.lead + y.lead;
                    }
                }
                if (cap) capitalize(t[static_cast<size_t>(k[static_cast<size_t>(a + n)])].core);
                again = true;
            }
        }
    }
}

struct Cue {
    std::vector<std::string> words;
};
const std::vector<Cue> &cues(const std::string &lang) {
    static const std::vector<Cue> en = {{{"no", "wait"}}, {{"i", "mean"}}, {{"or", "rather"}},
                                        {{"sorry", "i", "mean"}}, {{"scratch", "that"}}, {{"no", "sorry"}}};
    static const std::vector<Cue> de = {{{"nein", "warte"}}, {{"ich", "meine"}}, {{"ich", "mein"}},
                                        {{"nein", "ich", "meine"}}, {{"äh", "nein"}}, {{"oder", "besser"}},
                                        {{"nein", "sorry"}}};
    if (lang == "de") return de;
    return en;
}

// Words that often follow a cue and belong to it, not to the repair:
// "no wait, actually Postgres" must become "Postgres", not "actually Postgres".
bool soft_cue_word(const std::string &norm, const std::string &lang) {
    static const char *const en[] = {"actually", "sorry", "rather"};
    static const char *const de[] = {"eigentlich", "doch", "lieber", "sorry"};
    if (lang == "de") {
        for (const char *w : de)
            if (norm == w) return true;
        return false;
    }
    for (const char *w : en)
        if (norm == w) return true;
    return false;
}

void rule_self_correction(std::vector<Tok> &t, const std::string &lang) {
    for (const Cue &c : cues(lang)) {
        std::vector<int> k;
        for (int i = 0; i < static_cast<int>(t.size()); ++i)
            if (!t[static_cast<size_t>(i)].removed) k.push_back(i);
        const int m0 = static_cast<int>(c.words.size());
        for (int a = 1; a + m0 < static_cast<int>(k.size()); ++a) {
            bool eq = true;
            for (int j = 0; j < m0 && eq; ++j) eq = t[static_cast<size_t>(k[static_cast<size_t>(a + j)])].norm == c.words[static_cast<size_t>(j)];
            if (!eq) continue;
            // Take soft cue words into the cue while a repair word still follows.
            int m = m0;
            while (a + m + 1 < static_cast<int>(k.size()) &&
                   soft_cue_word(t[static_cast<size_t>(k[static_cast<size_t>(a + m)])].norm, lang))
                ++m;
            // Repair = what follows the cue; anchor = its first word earlier on.
            const std::string &r0 = t[static_cast<size_t>(k[static_cast<size_t>(a + m)])].norm;
            int from = a - 1; // fallback: the one word before the cue
            for (int b = a - 1; b >= std::max(0, a - 6); --b) {
                if (t[static_cast<size_t>(k[static_cast<size_t>(b)])].norm == r0) {
                    from = b;
                    break;
                }
                if (b < a - 1 && is_sentence_end(t[static_cast<size_t>(k[static_cast<size_t>(b)])].trail)) break;
            }
            const bool cap = sentence_start(t, k[static_cast<size_t>(from)]) &&
                             is_capitalized(t[static_cast<size_t>(k[static_cast<size_t>(from)])].core);
            for (int b = from; b < a + m; ++b) t[static_cast<size_t>(k[static_cast<size_t>(b)])].removed = true;
            const int p = prev_kept(t, k[static_cast<size_t>(a + m)]);
            if (p >= 0 && t[static_cast<size_t>(p)].trail == ",") t[static_cast<size_t>(p)].trail.clear();
            if (cap) capitalize(t[static_cast<size_t>(k[static_cast<size_t>(a + m)])].core);
            break; // one per cue kind per pass
        }
    }
}

struct Command {
    std::vector<std::string> words;
    const char *mark;
};
const std::vector<Command> &commands(const std::string &lang) {
    static const std::vector<Command> en = {
        {{"new", "paragraph"}, "\n\n"}, {{"new", "line"}, "\n"}, {{"question", "mark"}, "?"},
        {{"exclamation", "mark"}, "!"}, {{"exclamation", "point"}, "!"}, {{"full", "stop"}, "."},
        {{"period"}, "."}, {{"comma"}, ","}, {{"semicolon"}, ";"}, {{"colon"}, ":"}};
    static const std::vector<Command> de = {
        {{"neuer", "absatz"}, "\n\n"}, {{"neue", "zeile"}, "\n"}, {{"fragezeichen"}, "?"},
        {{"ausrufezeichen"}, "!"}, {{"doppelpunkt"}, ":"}, {{"semikolon"}, ";"}, {{"komma"}, ","},
        {{"punkt"}, "."}};
    if (lang == "de") return de;
    return en;
}

void rule_spoken_punctuation(std::vector<Tok> &t, const std::string &lang) {
    for (int i = 0; i < static_cast<int>(t.size()); ++i) {
        if (t[static_cast<size_t>(i)].removed) continue;
        for (const Command &c : commands(lang)) {
            std::vector<int> idx;
            for (int j = i; j < static_cast<int>(t.size()) && idx.size() < c.words.size(); ++j)
                if (!t[static_cast<size_t>(j)].removed) idx.push_back(j);
            if (idx.size() < c.words.size()) continue;
            bool eq = true;
            for (size_t j = 0; j < c.words.size() && eq; ++j) eq = t[static_cast<size_t>(idx[j])].norm == c.words[j];
            if (!eq) continue;
            const int p = prev_kept(t, i);
            for (int j : idx) t[static_cast<size_t>(j)].removed = true;
            const std::string mark = c.mark;
            const int n = next_kept(t, idx.back());
            if (mark[0] == '\n') {
                if (n >= 0) {
                    t[static_cast<size_t>(n)].w.sep = mark;
                    capitalize(t[static_cast<size_t>(n)].core);
                }
            } else {
                if (p >= 0) {
                    Tok &pv = t[static_cast<size_t>(p)];
                    std::string closers;
                    for (char ch : pv.trail)
                        if (ch == ')' || ch == ']' || ch == '"' || ch == '\'') closers += ch;
                    pv.trail = mark + closers;
                }
                if (n >= 0 && (mark == "." || mark == "?" || mark == "!")) capitalize(t[static_cast<size_t>(n)].core);
            }
            break;
        }
    }
}

// ------------------------------------------------------------- numbers ----

long en_unit(const std::string &w) {
    static const char *const u[] = {"zero",    "one",     "two",       "three",    "four",     "five",    "six",
                                    "seven",   "eight",   "nine",      "ten",      "eleven",   "twelve",  "thirteen",
                                    "fourteen", "fifteen", "sixteen",  "seventeen", "eighteen", "nineteen"};
    for (long i = 0; i < 20; ++i)
        if (w == u[i]) return i;
    static const char *const tens[] = {"twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
    for (long i = 0; i < 8; ++i)
        if (w == tens[i]) return (i + 2) * 10;
    return -1;
}

// English number words starting at kept position a: value and words used.
bool parse_en(const std::vector<Tok> &t, const std::vector<int> &k, size_t a, long &value, size_t &used) {
    enum { kNone, kUnit, kTeen, kTens, kHundred, kThousand };
    long total = 0, cur = 0;
    int last = kNone;
    size_t i = a;
    for (; i < k.size(); ++i) {
        const Tok &x = t[static_cast<size_t>(k[i])];
        const std::string &w = x.norm;
        long v = en_unit(w);
        bool compound = false;
        if (v < 0 && x.core.find('-') != std::string::npos) { // "twenty-one"
            const long tv = en_unit(normalize_text(x.core.substr(0, x.core.find('-'))));
            const long uv = en_unit(normalize_text(x.core.substr(x.core.find('-') + 1)));
            if (tv >= 20 && uv > 0 && uv < 10) {
                v = tv + uv;
                compound = true;
            }
        }
        if (v >= 0) {
            if (last == kNone) cur = v;
            else if (last == kTens && v > 0 && v < 10) cur += v;
            else if ((last == kHundred || last == kThousand) && v < 100) cur += v;
            else break;
            last = compound || (last == kTens) ? kUnit : (v < 10 ? kUnit : (v < 20 ? kTeen : kTens));
        } else if (w == "hundred" && last != kNone && last != kHundred && cur % 100 != 0 && cur < 100) {
            cur *= 100;
            last = kHundred;
        } else if (w == "thousand" && last != kNone && last != kThousand && total == 0) {
            total = cur * 1000;
            cur = 0;
            last = kThousand;
        } else if (w == "and" && (last == kHundred || last == kThousand) && i + 1 < k.size() &&
                   en_unit(t[static_cast<size_t>(k[i + 1])].norm) >= 0 && x.trail.empty()) {
            continue;
        } else {
            break;
        }
        if (!x.trail.empty()) {
            ++i;
            break;
        }
    }
    if (last == kNone) return false;
    value = total + cur;
    used = i - a;
    // A trailing "and" is not part of the number.
    while (used > 1 && t[static_cast<size_t>(k[a + used - 1])].norm == "and") --used;
    return true;
}

long de_small(const std::string &w, size_t &len) {
    static const std::pair<const char *, long> u[] = {
        {"siebzehn", 17}, {"sechzehn", 16}, {"dreizehn", 13}, {"vierzehn", 14}, {"fünfzehn", 15}, {"achtzehn", 18},
        {"neunzehn", 19}, {"zwanzig", 20},  {"dreißig", 30},  {"vierzig", 40},  {"fünfzig", 50},  {"sechzig", 60},
        {"siebzig", 70},  {"achtzig", 80},  {"neunzig", 90},  {"zwölf", 12},    {"elf", 11},      {"zehn", 10},
        {"null", 0},      {"eins", 1},      {"zwei", 2},      {"drei", 3},      {"vier", 4},      {"fünf", 5},
        {"sechs", 6},     {"sieben", 7},    {"acht", 8},      {"neun", 9},      {"ein", 1}};
    for (const auto &p : u) {
        const size_t l = std::strlen(p.first);
        if (w.compare(0, l, p.first) == 0) {
            len = l;
            return p.second;
        }
    }
    return -1;
}

// German number word ("dreihundertvierzig", "fünfundzwanzig"); -1 if not one.
long parse_de_word(const std::string &w) {
    if (w.empty()) return -1;
    long total = 0, cur = 0;
    size_t i = 0;
    bool any = false;
    while (i < w.size()) {
        const std::string rest = w.substr(i);
        size_t len = 0;
        if (rest.compare(0, 7, "tausend") == 0) {
            total += (any ? cur : 1) * 1000;
            cur = 0;
            i += 7;
            any = true;
            continue;
        }
        if (rest.compare(0, 7, "hundert") == 0) {
            cur = (cur == 0 ? 1 : cur) * 100;
            i += 7;
            any = true;
            continue;
        }
        long v = de_small(rest, len);
        if (v < 0) return -1;
        i += len;
        // "fünfundzwanzig": unit + "und" + tens.
        if (v < 10 && w.compare(i, 3, "und") == 0) {
            size_t l2 = 0;
            const long tens = de_small(w.substr(i + 3), l2);
            if (tens >= 20 && tens % 10 == 0) {
                v += tens;
                i += 3 + l2;
            }
        }
        cur += v;
        any = true;
    }
    if (!any) return -1;
    return total + cur;
}

void rule_numbers(std::vector<Tok> &t, const std::string &lang) {
    std::vector<int> k;
    for (int i = 0; i < static_cast<int>(t.size()); ++i)
        if (!t[static_cast<size_t>(i)].removed) k.push_back(i);
    for (size_t a = 0; a < k.size(); ++a) {
        long value = -1;
        size_t used = 0;
        if (lang == "de") {
            const Tok &x = t[static_cast<size_t>(k[a])];
            if (x.norm == "ein" || x.norm == "eine" || x.norm == "eins") continue; // articles
            value = parse_de_word(x.norm);
            used = value >= 0 ? 1 : 0;
        } else if (!parse_en(t, k, a, value, used)) {
            value = -1;
        }
        if (value < 0 || used == 0) continue;
        const size_t after = a + used;
        const bool percent = after < k.size() && (t[static_cast<size_t>(k[after])].norm == "percent" ||
                                                  t[static_cast<size_t>(k[after])].norm == "prozent");
        if (used == 1 && value <= 12 && !percent) continue; // "one of them", "zwei Wochen": stay words
        Tok &first = t[static_cast<size_t>(k[a])];
        std::string trail = t[static_cast<size_t>(k[after - 1])].trail;
        for (size_t j = a + 1; j < after; ++j) t[static_cast<size_t>(k[j])].removed = true;
        first.core = std::to_string(value);
        first.trail = trail;
        if (percent) {
            Tok &pc = t[static_cast<size_t>(k[after])];
            pc.removed = true;
            first.core += "%";
            first.trail = pc.trail;
            ++a;
        }
        a = after - 1;
    }
}

// --------------------------------------------------------------- hygiene ----

void rule_hygiene(std::vector<Tok> &t, bool first_was_cap) {
    // Punctuation-only tokens attach to the previous kept word.
    for (int i = 0; i < static_cast<int>(t.size()); ++i) {
        Tok &x = t[static_cast<size_t>(i)];
        if (x.removed || !x.core.empty()) continue;
        const int p = prev_kept(t, i);
        if (p >= 0) t[static_cast<size_t>(p)].trail = merge_trail(t[static_cast<size_t>(p)].trail, x.lead + x.trail);
        x.removed = true;
    }
    for (auto &x : t)
        if (!x.removed && x.trail.size() > 1) x.trail = merge_trail(x.trail, "");
    // Capital at a sentence start (only where a removal exposed one, or after
    // a sentence end inside the text).
    int first = -1;
    for (int i = 0; i < static_cast<int>(t.size()); ++i)
        if (!t[static_cast<size_t>(i)].removed) {
            first = i;
            break;
        }
    if (first > 0 && first_was_cap) capitalize(t[static_cast<size_t>(first)].core);
    for (int i = first + 1; first >= 0 && i < static_cast<int>(t.size()); ++i) {
        if (t[static_cast<size_t>(i)].removed) continue;
        const int p = prev_kept(t, i);
        if (p >= 0 && is_sentence_end(t[static_cast<size_t>(p)].trail) && p != i - 1)
            capitalize(t[static_cast<size_t>(i)].core);
    }
}

} // namespace

CleanupResult cleanup_words(const std::vector<Word> &words, uint32_t mask, const std::string &lang) {
    CleanupResult r;
    if (words.empty() || mask == 0) {
        r.kept = words;
        r.all = words;
        return r;
    }
    std::vector<Tok> t(words.size());
    for (size_t i = 0; i < words.size(); ++i) {
        t[i].w = words[i];
        split_tok(t[i]);
    }
    const bool first_was_cap = is_capitalized(t[0].core);
    const std::string l = lang.size() >= 2 ? lang.substr(0, 2) : lang;
    if (mask & kCleanFillers) rule_fillers(t, l);
    if (mask & kCleanRepeats) rule_repeats(t, l);
    if (mask & kCleanSelfCorrection) rule_self_correction(t, l);
    if (mask & kCleanSpokenPunctuation) rule_spoken_punctuation(t, l);
    if (mask & kCleanNumbers) rule_numbers(t, l);
    if (mask & kCleanHygiene) rule_hygiene(t, first_was_cap);
    bool first_kept = true;
    for (size_t i = 0; i < t.size(); ++i) {
        Tok &x = t[i];
        if (x.removed) {
            Word w = words[i];
            w.flags |= kRemovedFlag;
            r.all.push_back(std::move(w));
            r.changed = true;
            continue;
        }
        rebuild(x);
        if (x.w.text != words[i].text) r.changed = true;
        if (first_kept && !x.w.sep.empty() && x.w.sep[0] != '\n') x.w.sep = words.front().sep;
        first_kept = false;
        x.w.norm = normalize_text(x.w.text);
        r.kept.push_back(x.w);
        r.all.push_back(x.w);
    }
    return r;
}

std::string cleanup_text(const std::string &text, uint32_t mask, const std::string &lang) {
    std::vector<Word> w = split_words(text);
    fill_norms(w);
    return join_words(cleanup_words(w, mask, lang).kept);
}

} // namespace parlance
