#include "cleanup.h"

#include "vocaret.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace vocaret {

namespace {

constexpr uint32_t kRemovedFlag = VOCARET_WORD_FLAG_REMOVED;
constexpr uint32_t kVocabFlag = VOCARET_WORD_FLAG_VOCABULARY;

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
    // "m" stands for the squeezed "mm"/"mmm"; the letter itself is a word
    // ("5 m long", "option M").
    if (q == "m" && norm.size() < 2) return false;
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

bool is_symbol_word(const std::string &norm);

// --------------------------------------------------------------- rules ----

void rule_fillers(std::vector<Tok> &t, const std::string &lang) {
    for (int i = 0; i < static_cast<int>(t.size()); ++i) {
        Tok &x = t[static_cast<size_t>(i)];
        if (x.removed || (x.w.flags & kVocabFlag) || !is_filler(x.norm, lang)) continue;
        // "dash m" is the flag -m, not a hesitation.
        if (const int pk = prev_kept(t, i); pk >= 0 && is_symbol_word(t[static_cast<size_t>(pk)].norm)) continue;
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
                    // Spoken symbols are doubled on purpose ("dash dash watch", "dot dot slash").
                    eq = !x.norm.empty() && x.norm == y.norm && !(x.w.flags & kVocabFlag) && !is_symbol_word(x.norm);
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
    // Strong cues are corrections whenever they are said; weak ones ("sorry",
    // "I mean", "actually") need a pause before them and a repair parallel to
    // what it replaces ("30 seconds, sorry, 60 seconds").
    bool strong;
    // May open a new sentence and still repair the end of the previous one:
    // engines punctuate the pause before a correction as a full stop
    // ("...to Redis. No, wait, Postgres.").
    bool cross;
};
std::vector<Cue> longest_first(std::vector<Cue> v) {
    std::stable_sort(v.begin(), v.end(), [](const Cue &a, const Cue &b) { return a.words.size() > b.words.size(); });
    return v;
}
const std::vector<Cue> &cues(const std::string &lang) {
    static const std::vector<Cue> en = longest_first({
        {{"no", "wait"}, true, true},      {{"wait", "no"}, true, true},     {{"no", "no"}, true, false},
        {{"no", "actually"}, true, true},  {{"actually", "no"}, true, true}, {{"sorry", "i", "mean"}, true, true},
        {{"no", "i", "mean"}, true, true}, {{"or", "rather"}, true, false},  {{"scratch", "that"}, true, true},
        {{"no", "sorry"}, true, true},     {{"i", "mean"}, false, false},    {{"sorry"}, false, false},
        {{"actually"}, false, false},      {{"rather"}, false, false},
        // Ordinary words far more often than corrections ("what I meant to
        // say", "the correction was approved", "oops, I forgot"): as strong
        // cues they deleted the words before them, across sentences too.
        {{"i", "meant"}, false, false},    {{"correction"}, false, false},   {{"oops"}, false, false},
    });
    static const std::vector<Cue> de = longest_first({
        {{"nein", "warte"}, true, true},        {{"ich", "meine"}, true, false},  {{"ich", "mein"}, true, false},
        {{"nein", "ich", "meine"}, true, true}, {{"äh", "nein"}, true, true},     {{"oder", "besser"}, true, false},
        {{"nein", "sorry"}, true, true},        {{"korrektur"}, false, false}, // "die Korrektur wurde genehmigt"
    });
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

bool function_word(const std::string &n, const std::string &lang) {
    if (lang == "de") return no_comma_after(n, "de");
    return is_function_word_en(n);
}

bool numberish(const Tok &x) {
    if (x.core.find_first_of("0123456789") != std::string::npos) return true;
    static const std::set<std::string> w = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight",
                                            "nine", "ten", "eleven", "twelve", "fifteen", "twenty", "thirty",
                                            "forty", "fifty", "sixty", "hundred", "thousand", "million", "first",
                                            "second", "third", "fourth", "fifth", "eins", "zwei", "drei", "vier",
                                            "fünf", "sechs", "sieben", "acht", "neun", "zehn", "zwanzig", "hundert"};
    return w.count(x.norm) > 0;
}

void decapitalize(std::string &s) {
    if (!s.empty() && s[0] >= 'A' && s[0] <= 'Z') s[0] = static_cast<char>(s[0] + 32);
}

// Cue at kept position c, or null. Vocabulary words never form a cue.
const Cue *match_cue(const std::vector<Tok> &t, const std::vector<int> &k, size_t c, const std::string &lang) {
    for (const Cue &cue : cues(lang)) {
        if (c + cue.words.size() > k.size()) continue;
        bool ok = true;
        for (size_t j = 0; j < cue.words.size() && ok; ++j) {
            const Tok &x = t[static_cast<size_t>(k[c + j])];
            ok = x.norm == cue.words[j] && !(x.w.flags & kVocabFlag);
            // "No. Wait." is still one cue, but only for cues that may cross sentences.
            if (ok && j + 1 < cue.words.size() && is_sentence_end(x.trail) && !cue.cross) ok = false;
        }
        if (ok) return &cue;
    }
    return nullptr;
}

bool pause_before(const std::vector<Tok> &t, const std::vector<int> &k, size_t c) {
    if (c == 0) return false;
    const Tok &p = t[static_cast<size_t>(k[c - 1])];
    const Tok &x = t[static_cast<size_t>(k[c])];
    if (p.trail.find_first_of(",;:") != std::string::npos) return true;
    return p.w.t1_ms >= 0 && x.w.t0_ms >= 0 && x.w.t0_ms - p.w.t1_ms >= 250;
}

// Finds one "reparandum - cue - repair" and keeps only the repair:
//   "use Redis, no wait, actually Postgres for sessions" -> "use Postgres for sessions"
//   "meet on Tuesday. No, wait, on Wednesday."           -> "meet on Wednesday."
//   "set it to 30 seconds, sorry, 60 seconds"            -> "set it to 60 seconds"
bool repair_once(std::vector<Tok> &t, const std::string &lang) {
    std::vector<int> k;
    for (int i = 0; i < static_cast<int>(t.size()); ++i)
        if (!t[static_cast<size_t>(i)].removed) k.push_back(i);
    auto T = [&](size_t i) -> Tok & { return t[static_cast<size_t>(k[i])]; };
    const size_t n = k.size();
    size_t sent = 0; // kept position where the current sentence starts
    for (size_t c = 0; c < n; ++c) {
        if (c > 0 && is_sentence_end(T(c - 1).trail)) sent = c;
        const Cue *cue = match_cue(t, k, c, lang);
        if (!cue) continue;
        size_t m = cue->words.size();
        // Take soft cue words into a strong cue while a repair word still follows.
        while (cue->strong && c + m + 1 < n && soft_cue_word(T(c + m).norm, lang)) ++m;
        if (c + m >= n) continue;

        size_t scope = sent;
        const bool opens_sentence = c == sent;
        if (opens_sentence) {
            // Repairs the previous sentence's end, unless that was a question
            // ("Is it ready? No wait, not yet." answers it).
            if (!cue->strong || !cue->cross || c == 0 || T(c - 1).trail.find('?') != std::string::npos) continue;
            scope = c - 1;
            while (scope > 0 && !is_sentence_end(T(scope - 1).trail)) --scope;
        }

        // The repair runs to the end of its sentence; its head is the leading
        // content words, up to a function word or a comma (at most 4).
        const size_t y = c + m;
        size_t yend = y;
        while (yend + 1 < n && !is_sentence_end(T(yend).trail)) ++yend;
        const size_t ylen = yend - y + 1;
        size_t h = 1;
        while (h < ylen && h < 4 && T(y + h - 1).trail.find_first_of(",;:") == std::string::npos &&
               !function_word(T(y + h).norm, lang))
            ++h;

        // Anchor: the repair restarts from a word already said ("on Tuesday ... on Wednesday").
        long anchor = -1;
        const std::string y0 = T(y).norm;
        if (ylen >= 2 || !function_word(y0, lang))
            for (long b = static_cast<long>(c) - 1; b >= static_cast<long>(scope); --b)
                if (T(static_cast<size_t>(b)).norm == y0) {
                    anchor = b;
                    break;
                }
        size_t from;
        const bool whole_sentence = opens_sentence && cue->words.size() == 2 && cue->words[0] == "scratch";
        if (whole_sentence) from = scope;
        else if (anchor >= 0) from = static_cast<size_t>(anchor);
        else from = c >= scope + h ? c - h : scope;
        if (from >= c) continue;

        if (!cue->strong && !pause_before(t, k, c)) continue;
        if (anchor < 0 && !whole_sentence) {
            // The replaced words parallel the repair: a number for a number, a
            // name for a name. The reparandum may be shorter than the repair's
            // head ("thirty, sorry, sixty seconds"; "Ask Bob, no wait, Alice
            // Smith"), so try the nearer starts too.
            const Tok &hd = T(y);
            auto parallel = [&](size_t f) {
                const Tok &r = T(f);
                return (numberish(r) && numberish(hd)) ||
                       (f != sent && f != scope && is_capitalized(r.core) && is_capitalized(hd.core)) ||
                       ((r.w.flags & kVocabFlag) && (hd.w.flags & kVocabFlag));
            };
            bool found = false;
            for (size_t f = from; f < c && !found; ++f)
                if (parallel(f)) {
                    from = f;
                    found = true;
                }
            // A weak cue repairs only what parallels the repair. A strong one
            // falls back to as many words as the repair's head has.
            if (!found && !cue->strong) continue;
        }

        const bool cap = sentence_start(t, k[from]) && is_capitalized(T(from).core);
        const bool y_was_initial = is_sentence_end(T(y - 1).trail);
        {
            std::string heard;
            for (size_t b = from; b <= y; ++b)
                heard += (b > from ? " " : "") + T(b).lead + T(b).core + (b < y ? T(b).trail : std::string());
            T(y).w.original = heard;
        }
        for (size_t b = from; b < y; ++b) T(b).removed = true;
        const int p = prev_kept(t, k[y]);
        if (p >= 0 && t[static_cast<size_t>(p)].trail == ",") t[static_cast<size_t>(p)].trail.clear();
        if (cap) {
            capitalize(T(y).core);
        } else if (lang == "en" && y_was_initial && !sentence_start(t, k[y]) && !(T(y).w.flags & kVocabFlag) &&
                   is_function_word_en(y0) && y0 != "i") {
            // "...on Tuesday. No, wait. On Wednesday." -> "on", mid-sentence
            decapitalize(T(y).core);
        }
        return true;
    }
    return false;
}

void rule_self_correction(std::vector<Tok> &t, const std::string &lang) {
    for (int guard = 0; guard < 6 && repair_once(t, lang); ++guard) {
    }
}

// ------------------------------------------------------ spoken symbols ----

// Modes: infix glues both sides ("src/app"), flag only to the right
// ("ls -la"); dash is a flag before one letter or as "dash dash" ("-m",
// "--watch") and a hyphen between words ("payments-service").
enum class SymMode { Infix, Flag, Dash };
struct Sym {
    const char *word;
    const char *ch;
    SymMode mode;
};

const Sym *symbol_of(const std::string &norm) {
    static const Sym syms[] = {{"slash", "/", SymMode::Infix},  {"backslash", "\\", SymMode::Infix},
                               {"dot", ".", SymMode::Infix},    {"underscore", "_", SymMode::Infix},
                               {"hyphen", "-", SymMode::Infix}, {"tilde", "~", SymMode::Infix},
                               {"dash", "-", SymMode::Dash},    {"minus", "-", SymMode::Flag}};
    for (const Sym &s : syms)
        if (norm == s.word) return &s;
    return nullptr;
}
bool is_symbol_word(const std::string &norm) { return symbol_of(norm) != nullptr; }

// Words a path or name never glues onto: "run /compact", not "run/compact";
// "Tippe /compact", not "Tippe/compact".
bool no_glue_left(const std::string &n, const std::string &lang) {
    static const std::set<std::string> de = {
        "tippe", "tipp", "öffne", "öffnen", "starte", "starten", "führe", "schreibe", "schreib", "nutze",
        "verwende", "lautet", "heißt", "ist", "sind", "datei", "ordner", "befehl", "pfad", "verzeichnis",
        "kommando", "gib", "eingeben", "aus", "mit", "und", "oder", "dann", "mal", "nach", "im", "lies", "lade"};
    if (lang == "de" && (de.count(n) > 0 || no_comma_after(n, "de"))) return true;
    static const std::set<std::string> s = {
        "open", "type", "call", "invoke", "edit", "create", "rename", "import", "export", "install", "uninstall",
        "say", "hit", "enter", "press", "cd", "ls", "cat", "npm", "npx", "pnpm", "yarn", "git", "cargo", "pip",
        "node", "python", "run", "use", "used", "using", "add", "update", "fix", "change", "move", "check", "send",
        "ask", "tell", "write", "read", "see", "look", "need", "want", "try", "keep", "put", "set", "get", "go",
        "make", "do", "does", "did", "please", "now", "also", "just", "then", "delete", "remove", "show", "find",
        "test", "build", "start", "stop", "copy", "paste", "load", "save", "file", "folder", "directory", "path"};
    return is_function_word_en(n) || s.count(n) > 0;
}

bool sym_word(const Tok &x) { return !(x.w.flags & kVocabFlag) && x.lead.empty() && symbol_of(x.norm); }

void rule_spoken_symbols(std::vector<Tok> &t, const std::string &lang) {
    std::vector<int> k;
    for (int i = 0; i < static_cast<int>(t.size()); ++i)
        if (!t[static_cast<size_t>(i)].removed) k.push_back(i);
    auto T = [&](size_t i) -> Tok & { return t[static_cast<size_t>(k[i])]; };
    for (size_t a = 0; a < k.size(); ++a) {
        if (!sym_word(T(a))) continue;
        // A run of symbol words ("dash dash", "dot dot slash"); commas the
        // model put between them mark pauses, not punctuation.
        size_t j = a;
        std::string chars;
        SymMode mode = symbol_of(T(a).norm)->mode;
        bool broken = false;
        float conf = 1.0f;
        while (j < k.size() && sym_word(T(j))) {
            const Sym *sy = symbol_of(T(j).norm);
            chars += sy->ch;
            if (j > a && sy->mode == SymMode::Infix) mode = SymMode::Infix;
            conf = std::min(conf, T(j).w.conf);
            if (T(j).trail.find_first_not_of(',') != std::string::npos) {
                broken = true; // "...dot." ends the sentence: nothing to attach to
                break;
            }
            ++j;
        }
        if (broken || j >= k.size()) {
            a = j;
            continue;
        }
        Tok &right = T(j);
        // The model wrote the symbol as well as the word ("slash /compact").
        if (right.core.compare(0, chars.size(), chars) == 0) {
            for (size_t b = a; b < j; ++b) T(b).removed = true;
            a = j;
            continue;
        }
        const int li = prev_kept(t, k[a]);
        Tok *left = li >= 0 ? &t[static_cast<size_t>(li)] : nullptr;
        // Needs a real word on the right: "a dash of salt", "five minus two" stay prose.
        if (right.core.empty() || !right.lead.empty() || is_function_word_en(right.norm) ||
            (left && numberish(*left) && numberish(right))) {
            a = j;
            continue;
        }
        // "minus" on its own is arithmetic or prose ("revenue minus costs")
        // unless a flag-like word follows ("ls minus la", "minus 1").
        if (mode == SymMode::Flag && chars.size() == 1 && right.norm.size() > 3 && !numberish(right)) {
            a = j;
            continue;
        }
        const bool left_ok =
            left && !left->core.empty() && left->trail.empty() && !no_glue_left(left->norm, lang) && !symbol_of(left->norm);
        bool glue_left = left_ok;
        if (mode == SymMode::Flag) glue_left = false;
        else if (mode == SymMode::Dash) glue_left = left_ok && chars.size() == 1 && right.core.size() > 1;

        std::string heard = glue_left ? (left->w.original.empty() ? left->core : left->w.original) : std::string();
        for (size_t b = a; b <= j; ++b) heard += (heard.empty() ? "" : " ") + T(b).core;
        for (size_t b = a; b < j; ++b) T(b).removed = true;
        if (glue_left) {
            left->w.original = heard;
            left->core += chars + right.core;
            left->trail = right.trail;
            left->w.t1_ms = right.w.t1_ms;
            left->w.conf = std::min({left->w.conf, conf, right.w.conf});
            left->norm = normalize_text(left->core);
            right.removed = true;
        } else {
            right.core = chars + right.core;
            right.w.original = heard;
            if (T(a).w.t0_ms >= 0) right.w.t0_ms = T(a).w.t0_ms;
            right.w.conf = std::min(conf, right.w.conf);
            right.norm = normalize_text(right.core);
        }
        a = j;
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

// ------------------------------------------------------------ commands ----
//
// A sentence is a command only if the whole sentence is one, and only the
// last sentence of an utterance is: "We should send it after review." stays
// dictation, "...after review. Send it." sends. "Literally send it." dictates
// the words.

struct CommandMatch {
    uint32_t kind = 0;
    std::vector<size_t> target, replacement; // positions in the matched words
};

bool seq_is(const std::vector<std::string> &w, std::initializer_list<const char *> p) {
    if (w.size() != p.size()) return false;
    size_t i = 0;
    for (const char *x : p)
        if (w[i++] != x) return false;
    return true;
}
bool seq_in(const std::vector<std::string> &w, std::initializer_list<std::initializer_list<const char *>> ps) {
    for (const auto &p : ps)
        if (seq_is(w, p)) return true;
    return false;
}
bool any_of_words(const std::string &w, std::initializer_list<const char *> p) {
    for (const char *x : p)
        if (w == x) return true;
    return false;
}
bool contains_any(const std::vector<std::string> &w, std::initializer_list<const char *> p) {
    for (const auto &x : w)
        if (any_of_words(x, p)) return true;
    return false;
}
std::vector<std::string> words_from(const std::vector<std::string> &w, size_t from) {
    return std::vector<std::string>(w.begin() + static_cast<std::ptrdiff_t>(std::min(from, w.size())), w.end());
}

// Politeness around a command ("Please send it.", "New line, please.",
// "Lösch bitte einfach das letzte Wort."): the positions of the words that remain.
std::vector<size_t> command_words(const std::vector<std::string> &w, const std::string &lang) {
    std::vector<size_t> all(w.size());
    for (size_t i = 0; i < w.size(); ++i) all[i] = i;
    if (lang == "de") {
        std::vector<size_t> out;
        for (size_t i : all)
            if (!any_of_words(w[i], {"bitte", "mal", "einfach", "jetzt", "hier", "danke"})) out.push_back(i);
        return out.empty() ? all : out;
    }
    size_t b = 0, e = w.size();
    while (b < e && w[b] == "please") ++b;
    while (e > b) {
        if (any_of_words(w[e - 1], {"please", "thanks", "now", "here"})) --e;
        else if (e - b >= 2 && ((w[e - 2] == "thank" && w[e - 1] == "you") || (w[e - 2] == "for" && w[e - 1] == "me"))) e -= 2;
        else break;
    }
    if (b >= e) return all;
    return std::vector<size_t>(all.begin() + static_cast<std::ptrdiff_t>(b), all.begin() + static_cast<std::ptrdiff_t>(e));
}

// Replace and Delete name the words to change: "Replace cache with Redis",
// "Delete the word basically". A target that starts with an article or a
// pronoun names a thing instead ("Change the timeout to thirty seconds",
// "Remove it from the list", "Lösche die alten Logs"), and so does one with
// "in the ..." inside it: that is an instruction to whoever reads the
// message, and it is dictated as said.
bool determiner(const std::string &n, const std::string &lang) {
    static const std::set<std::string> en = {"the", "a", "an", "this", "that", "these", "those", "my", "our",
                                             "your", "their", "his", "her", "its", "all", "some", "every", "each",
                                             "any", "it", "them", "him", "everything", "something", "anything"};
    static const std::set<std::string> de = {"der", "die", "das", "den", "dem", "des", "ein", "eine", "einen",
                                             "einem", "einer", "eines", "dieser", "diese", "dieses", "diesen",
                                             "diesem", "mein", "meine", "meinen", "unser", "unsere", "unseren",
                                             "alle", "alles", "es", "ihn", "sie", "ihm", "ihnen"};
    return (lang == "de" ? de : en).count(n) > 0;
}
bool preposition(const std::string &n, const std::string &lang) {
    static const std::set<std::string> en = {"in", "on", "at", "for", "from", "to", "of", "with", "into", "onto",
                                             "inside", "under", "over", "across", "by", "about", "after",
                                             "before", "between", "without"};
    static const std::set<std::string> de = {"in", "auf", "für", "von", "mit", "aus", "bei", "nach", "an", "zu",
                                             "über", "unter", "vor", "durch", "gegen", "ohne", "hinter",
                                             "neben", "zwischen"};
    return (lang == "de" ? de : en).count(n) > 0;
}
// "im", "zum", ...: a preposition and an article in one word.
bool contracted_preposition_de(const std::string &n) {
    static const std::set<std::string> s = {"im", "am", "zum", "zur", "beim", "vom", "ins", "ans", "aufs", "fürs", "ums"};
    return s.count(n) > 0;
}
// "the word X", "das Wort X": the words after it are quoted.
bool quote_marker(const std::string &n, const std::string &lang) {
    if (lang == "de") return any_of_words(n, {"wort", "wörter", "phrase", "begriff", "satzteil", "wendung", "ausdruck"});
    return any_of_words(n, {"word", "words", "phrase", "term"});
}

// Moves `from` past "the word" / "das Wort"; true when the words were quoted that way.
bool skip_quote(const std::vector<std::string> &w, size_t &from, size_t end, const std::string &lang) {
    size_t f = from;
    const bool article = lang == "de" ? any_of_words(w[f], {"das", "die", "den", "dem"})
                                      : any_of_words(w[f], {"the", "that"});
    if (f + 1 < end && article && quote_marker(w[f + 1], lang)) ++f;
    if (f + 1 < end && quote_marker(w[f], lang)) {
        from = f + 1;
        return true;
    }
    return false;
}

// [b, e) reads as words to find or to write: short, no "in the ..." inside,
// and a target does not start with an article or a pronoun.
bool literal_span(const std::vector<std::string> &w, size_t b, size_t e, const std::string &lang, bool target) {
    if (b >= e || e - b > (target ? 4u : 5u)) return false;
    if (target && determiner(w[b], lang)) return false;
    for (size_t i = b; i < e; ++i) {
        if (lang == "de" && contracted_preposition_de(w[i])) return false;
        if (i + 1 < e && preposition(w[i], lang) && determiner(w[i + 1], lang)) return false;
    }
    return true;
}

// Length of the delete verb at the start ("delete", "take out"; "lösche"), 0 if none.
size_t delete_verb(const std::vector<std::string> &w, const std::string &lang) {
    if (w.empty()) return 0;
    if (lang == "de") return any_of_words(w[0], {"lösche", "lösch", "entferne", "entfern", "streiche", "streich"}) ? 1 : 0;
    if (any_of_words(w[0], {"delete", "remove", "erase"})) return 1;
    if (w.size() >= 2 && w[0] == "take" && w[1] == "out") return 2;
    return 0;
}

// "Delete the last word", "Remove the previous sentence", "Delete that word",
// "Delete the word before"; "Lösch das letzte Wort", "Entferne den Satz
// davor", "Nimm den letzten Satz weg". `unit` is "word"/"sentence" or "wort"/"satz".
bool delete_last(const std::vector<std::string> &w, const std::string &lang, const std::string &unit) {
    const bool de = lang == "de";
    const size_t n = w.size();
    std::vector<std::string> r;
    if (const size_t v = delete_verb(w, lang)) r = words_from(w, v);
    else if (!de && n >= 2 && any_of_words(w[0], {"scratch", "drop", "cut", "lose"})) r = words_from(w, 1);
    else if (!de && n >= 3 && w[0] == "take" && w[1] == "off") r = words_from(w, 2);
    else if (!de && n >= 4 && w[0] == "get" && w[1] == "rid" && w[2] == "of") r = words_from(w, 3);
    // "Nimm den letzten Satz weg", "Lass das letzte Wort weg", "Nimm das letzte Wort raus"
    else if (de && n >= 3 && any_of_words(w[0], {"nimm", "lass"}) && any_of_words(w.back(), {"weg", "raus"}))
        r.assign(w.begin() + 1, w.end() - 1);
    // "Das letzte Wort löschen"
    else if (de && n >= 2 && any_of_words(w.back(), {"löschen", "entfernen", "streichen", "rausnehmen", "weglassen"}))
        r.assign(w.begin(), w.end() - 1);
    if (r.empty()) return false;
    if (de ? (seq_is(r, {"das", "wort", "davor"}) && unit == "wort") || (seq_is(r, {"den", "satz", "davor"}) && unit == "satz")
           : seq_is(r, {"the", unit.c_str(), "before"}) || seq_is(r, {unit.c_str(), "before"}) ||
                 seq_is(r, {"the", unit.c_str(), "at", "the", "end"}) || seq_is(r, {"the", unit.c_str(), "i", "just", "said"}))
        return true;
    if (r.size() < 2 || r.size() > 4 || r.back() != unit) return false;
    bool pointer = false;
    for (size_t i = 0; i + 1 < r.size(); ++i) {
        const std::string &x = r[i];
        const bool point = de ? any_of_words(x, {"letzte", "letzten", "vorherige", "vorherigen", "vorige", "vorigen",
                                                 "allerletzte", "allerletzten", "diesen", "dieses", "diese"})
                              : any_of_words(x, {"last", "previous", "that", "this", "final", "recent"});
        const bool filler = de ? any_of_words(x, {"das", "den", "die"}) : any_of_words(x, {"the", "very", "most", "whole"});
        if (!point && !filler) return false;
        pointer = pointer || point;
    }
    return pointer;
}

CommandMatch match_command(const std::vector<std::string> &w, const std::string &lang) {
    CommandMatch m;
    const size_t n = w.size();
    if (n == 0) return m;
    auto set = [&](uint32_t k) {
        m.kind = k;
        return m;
    };
    // Replace X with Y / Delete X, with the checks that tell edits from instructions.
    auto replace_at = [&](size_t i, size_t end) {
        size_t from = 1;
        const bool quoted = skip_quote(w, from, i, lang);
        if (from >= i) return m;
        if (!quoted && (!literal_span(w, from, i, lang, true) || !literal_span(w, i + 1, end, lang, false))) return m;
        for (size_t k = from; k < i; ++k) m.target.push_back(k);
        for (size_t k = i + 1; k < end; ++k) m.replacement.push_back(k);
        return set(VOCARET_COMMAND_REPLACE);
    };
    auto delete_words = [&](size_t verb) {
        size_t from = verb;
        const bool quoted = skip_quote(w, from, n, lang);
        if (from >= n || (!quoted && !literal_span(w, from, n, lang, true))) return m;
        for (size_t k = from; k < n; ++k) m.target.push_back(k);
        return set(VOCARET_COMMAND_DELETE);
    };

    if (lang == "de") {
        if (seq_in(w, {{"neue", "zeile"}, {"nächste", "zeile"}, {"zeilenumbruch"}, {"neue", "zeile", "beginnen"},
                       {"neue", "zeile", "anfangen"}, {"beginne", "eine", "neue", "zeile"},
                       {"mach", "eine", "neue", "zeile"}, {"füge", "eine", "neue", "zeile", "ein"},
                       {"zeilenumbruch", "einfügen"}, {"einen", "zeilenumbruch", "einfügen"},
                       {"geh", "in", "die", "nächste", "zeile"}}))
            return set(VOCARET_COMMAND_NEW_LINE);
        if (seq_in(w, {{"neuer", "absatz"}, {"nächster", "absatz"}, {"absatzumbruch"}, {"neuen", "absatz", "beginnen"},
                       {"beginne", "einen", "neuen", "absatz"}, {"mach", "einen", "neuen", "absatz"},
                       {"füge", "einen", "neuen", "absatz", "ein"}, {"absatz", "einfügen"}, {"absatzwechsel"},
                       {"ein", "neuer", "absatz"}, {"mach", "einen", "absatz"}, {"fang", "einen", "neuen", "absatz", "an"},
                       {"beginn", "einen", "neuen", "absatz"}}))
            return set(VOCARET_COMMAND_NEW_PARAGRAPH);
        if (seq_in(w, {{"rückgängig"}, {"rückgängig", "machen"}, {"mach", "das", "rückgängig"},
                       {"mache", "das", "rückgängig"}, {"das", "rückgängig", "machen"}, {"vergiss", "das"},
                       {"streich", "das"}, {"streiche", "das"}, {"lösch", "das"}, {"lösche", "das"},
                       {"nimm", "das", "zurück"}, {"nimm", "das", "gesagte", "zurück"}, {"das", "zurücknehmen"},
                       {"mach", "das", "letzte", "rückgängig"}, {"mach", "das", "gesagte", "rückgängig"},
                       {"vergiss", "was", "ich", "gerade", "gesagt", "habe"}}))
            return set(VOCARET_COMMAND_UNDO);
        if (seq_in(w, {{"abschicken"}, {"absenden"}, {"senden"}, {"schick", "es", "ab"}, {"schicke", "es", "ab"},
                       {"schick", "das", "ab"}, {"schicke", "das", "ab"}, {"sende", "es", "ab"}, {"sende", "das", "ab"},
                       {"schick", "die", "nachricht", "ab"}, {"schicke", "die", "nachricht", "ab"},
                       {"sende", "die", "nachricht"}, {"nachricht", "absenden"}, {"nachricht", "senden"},
                       {"nachricht", "abschicken"}, {"verschick", "das"}, {"verschicke", "das"}, {"verschick", "es"},
                       {"verschicke", "es"}}))
            return set(VOCARET_COMMAND_SEND);
        if (seq_in(w, {{"lösche", "alles"}, {"lösch", "alles"}, {"alles", "löschen"}, {"nachricht", "löschen"},
                       {"lösch", "die", "ganze", "nachricht"}, {"lösche", "die", "ganze", "nachricht"},
                       {"alles", "leeren"}, {"nachricht", "leeren"}, {"die", "nachricht", "leeren"},
                       {"leer", "das", "ganze", "feld"}, {"leere", "das", "ganze", "feld"}, {"leer", "die", "nachricht"},
                       {"leere", "die", "nachricht"}, {"verwirf", "den", "entwurf"}, {"verwirf", "den", "ganzen", "entwurf"}}))
            return set(VOCARET_COMMAND_CLEAR);
        if (delete_last(w, lang, "wort")) return set(VOCARET_COMMAND_DELETE_LAST_WORD);
        if (delete_last(w, lang, "satz")) return set(VOCARET_COMMAND_DELETE_LAST_SENTENCE);
        // "Mach daraus eine (nummerierte) Liste", "Mach eine Aufzählung daraus",
        // "Wandle das in eine Aufzählung um", "Nummeriere das".
        auto list_word = [](const std::string &x) {
            return any_of_words(x, {"liste", "aufzählung", "aufzählungsliste", "stichpunkte", "stichpunkten",
                                    "stichpunktliste", "nummerierung"});
        };
        bool numbered = false, listy = false;
        for (const auto &x : w) {
            numbered = numbered || x.compare(0, 6, "nummer") == 0;
            listy = listy || list_word(x);
        }
        const uint32_t list = numbered ? VOCARET_COMMAND_NUMBERED_LIST : VOCARET_COMMAND_BULLET_LIST;
        if (seq_in(w, {{"aufzählung"}, {"stichpunkte"}, {"nummerierte", "liste"}, {"nummerierung"}})) return set(list);
        auto daraus = [](const std::string &x) { return x == "daraus" || x == "draus"; };
        auto pointer_de = [](const std::string &x) { return any_of_words(x, {"das", "dies", "es"}); };
        if (any_of_words(w[0], {"mach", "mache"}) && n <= 7 &&
            (list_word(w.back()) || (n >= 2 && daraus(w.back()) && list_word(w[n - 2]))))
            return set(list);
        // "Wandle das in eine Aufzählung um", "Setz das in eine Liste um"; "Wandle sie ..." names a thing.
        if (any_of_words(w[0], {"wandle", "verwandle", "setz", "setze"}) && n >= 3 && n <= 7 && pointer_de(w[1]) &&
            w.back() == "um" && listy)
            return set(list);
        // "Formatier das als Aufzählung", "Als Stichpunkte formatieren"
        if (any_of_words(w[0], {"formatier", "formatiere"}) && n >= 3 && n <= 6 && pointer_de(w[1]) && w[2] == "als" && listy)
            return set(list);
        if (n >= 2 && n <= 4 && w[0] == "als" && any_of_words(w.back(), {"formatieren", "formatiert"}) && listy)
            return set(list);
        if (n >= 3 && n <= 5 && w.back() == "machen" && daraus(w[n - 2]) && listy) return set(list);
        if (any_of_words(w[0], {"nummeriere", "nummerier"}) && (n == 1 || (n == 2 && pointer_de(w[1]))))
            return set(VOCARET_COMMAND_NUMBERED_LIST);
        // "Ersetze X durch Y", "Ändere X zu Y", "Tausche X gegen Y aus"
        if (n >= 4 && any_of_words(w[0], {"ersetze", "ersetz", "ändere", "änder", "tausche", "tausch"})) {
            const bool change = w[0] == "ändere" || w[0] == "änder";
            const bool swap = w[0] == "tausche" || w[0] == "tausch";
            const size_t end = swap && w.back() == "aus" ? n - 1 : n;
            for (size_t i = 2; i + 1 < end; ++i)
                if (change ? any_of_words(w[i], {"zu", "in"})
                           : swap ? any_of_words(w[i], {"gegen", "durch"}) : any_of_words(w[i], {"durch", "mit"}))
                    return replace_at(i, end);
            return m;
        }
        if (const size_t v = delete_verb(w, lang); v && n >= v + 1 && n <= v + 5) return delete_words(v);
        return m;
    }

    // English
    if (seq_in(w, {{"new", "line"}, {"next", "line"}, {"line", "break"}, {"newline"}, {"start", "a", "new", "line"},
                   {"add", "a", "new", "line"}, {"insert", "a", "new", "line"}, {"insert", "a", "line", "break"},
                   {"add", "a", "line", "break"}}))
        return set(VOCARET_COMMAND_NEW_LINE);
    if (seq_in(w, {{"new", "paragraph"}, {"next", "paragraph"}, {"paragraph", "break"},
                   {"start", "a", "new", "paragraph"}, {"begin", "a", "new", "paragraph"},
                   {"add", "a", "new", "paragraph"}, {"insert", "a", "new", "paragraph"},
                   {"make", "a", "new", "paragraph"}, {"insert", "a", "paragraph", "break"},
                   {"add", "a", "paragraph", "break"}}))
        return set(VOCARET_COMMAND_NEW_PARAGRAPH);
    if (seq_in(w, {{"scratch", "that"}, {"scratch", "this"}, {"strike", "that"}, {"undo"}, {"undo", "that"},
                   {"undo", "last"}, {"undo", "the", "last", "part"}, {"undo", "what", "i", "just", "said"},
                   {"undo", "the", "last", "thing", "i", "said"}, {"undo", "the", "last", "bit"},
                   {"undo", "that", "last", "bit"}, {"take", "that", "back"},
                   {"take", "back", "what", "i", "just", "said"}, {"forget", "what", "i", "just", "said"},
                   {"ignore", "what", "i", "just", "said"}, {"ignore", "what", "i", "just", "dictated"},
                   {"scrap", "that"}, {"scrap", "that", "last", "part"}, {"scratch", "that", "last", "part"},
                   {"never", "mind"},
                   {"nevermind"}, {"delete", "that"}, {"remove", "that"}}))
        return set(VOCARET_COMMAND_UNDO);
    if (seq_in(w, {{"send"}, {"send", "it"}, {"send", "that"}, {"send", "this"}, {"send", "it", "now"},
                   {"send", "it", "off"}, {"send", "message"}, {"send", "the", "message"}, {"send", "this", "message"},
                   {"send", "the", "message", "now"}, {"submit"}, {"submit", "it"}, {"submit", "the", "message"}}))
        return set(VOCARET_COMMAND_SEND);
    if (n >= 2 && n <= 4 && any_of_words(w[0], {"clear", "delete", "erase", "wipe", "empty"}) &&
        seq_in(words_from(w, 1), {{"everything"}, {"all"}, {"it", "all"}, {"message"}, {"the", "message"},
                                  {"the", "whole", "message"}, {"the", "entire", "message"}, {"the", "message", "box"},
                                  {"the", "draft"}, {"the", "whole", "draft"}, {"the", "text"},
                                  {"the", "whole", "text"}, {"the", "whole", "thing"}}))
        return set(VOCARET_COMMAND_CLEAR);
    if (delete_last(w, lang, "word") || seq_is(w, {"backspace"})) return set(VOCARET_COMMAND_DELETE_LAST_WORD);
    if (delete_last(w, lang, "sentence")) return set(VOCARET_COMMAND_DELETE_LAST_SENTENCE);
    // Lists: "Make that a (bulleted | numbered) list", "Turn these into bullets",
    // "Bullet point that", "Number those", "Bullet list". Never with "of"
    // ("Make it a list of the open issues" is an instruction).
    {
        const bool numbered = contains_any(w, {"numbered", "ordered", "number", "numbers"});
        const uint32_t list = numbered ? VOCARET_COMMAND_NUMBERED_LIST : VOCARET_COMMAND_BULLET_LIST;
        auto pointer = [](const std::string &x) { return any_of_words(x, {"that", "this", "it", "these", "those", "them"}); };
        if (seq_in(w, {{"bullet", "list"}, {"bulleted", "list"}, {"bullet", "points"}, {"make", "a", "list"},
                       {"make", "a", "bullet", "list"}, {"make", "a", "bulleted", "list"}}))
            return set(VOCARET_COMMAND_BULLET_LIST);
        if (seq_in(w, {{"numbered", "list"}, {"numbered", "points"}, {"make", "a", "numbered", "list"}}))
            return set(VOCARET_COMMAND_NUMBERED_LIST);
        if ((n == 2 && w[0] == "bullet" && pointer(w[1])) || (n == 3 && w[0] == "bullet" && w[1] == "point" && pointer(w[2])) ||
            (n == 3 && w[0] == "bullet" && pointer(w[1]) && any_of_words(w[2], {"points", "items", "lines"})))
            return set(VOCARET_COMMAND_BULLET_LIST);
        if (w[0] == "number" && n >= 2 && n <= 3 && pointer(w[1]) &&
            (n == 2 || any_of_words(w[2], {"points", "items", "lines"})))
            return set(VOCARET_COMMAND_NUMBERED_LIST);
        if (n >= 3 && n <= 7 && any_of_words(w[0], {"make", "turn", "format", "convert", "put"}) && pointer(w[1]) &&
            any_of_words(w.back(), {"list", "bullets", "points", "items", "steps"}) &&
            contains_any(w, {"list", "bullet", "bullets", "bulleted", "numbered", "ordered"}) &&
            !contains_any(w, {"of"}))
            return set(list);
    }
    // "replace X with Y", "swap X for Y", "change X to Y"
    if (n >= 4 && any_of_words(w[0], {"replace", "swap", "change"})) {
        const bool change = w[0] == "change";
        for (size_t i = 2; i + 1 < n; ++i)
            if (change ? any_of_words(w[i], {"to", "into"}) : any_of_words(w[i], {"with", "by", "for"}))
                return replace_at(i, n);
        return m;
    }
    // "delete X", "remove the word X", "take out the phrase X"
    if (const size_t v = delete_verb(w, lang); v && n >= v + 1 && n <= v + 5) return delete_words(v);
    // Other verbs only with the words quoted: "Get rid of the word actually", "Cut the word basically".
    {
        size_t v = 0;
        if (n >= 3 && any_of_words(w[0], {"drop", "cut", "lose", "strike"})) v = 1;
        else if (n >= 5 && w[0] == "get" && w[1] == "rid" && w[2] == "of") v = 3;
        size_t from = v;
        if (v && n <= v + 5 && skip_quote(w, from, n, lang) && from < n) {
            for (size_t k = from; k < n; ++k) m.target.push_back(k);
            return set(VOCARET_COMMAND_DELETE);
        }
    }
    return m;
}

// Inline formatting between sentences: "...first point. New line. Second
// point." / "bullet point fix the tests bullet point update the changelog".
struct FormatWord {
    std::initializer_list<const char *> words;
    const char *sep;  // separator before the next word
    bool bullet;      // the next word starts a "- " item
};

void rule_commands(std::vector<Tok> &t, const std::string &lang, CleanupResult &r) {
    std::vector<int> k;
    for (int i = 0; i < static_cast<int>(t.size()); ++i)
        if (!t[static_cast<size_t>(i)].removed && !t[static_cast<size_t>(i)].norm.empty()) k.push_back(i);
    if (k.empty()) return;
    auto T = [&](size_t i) -> Tok & { return t[static_cast<size_t>(k[i])]; };

    // 1. The last sentence as a whole.
    size_t s0 = k.size() - 1;
    while (s0 > 0 && !is_sentence_end(T(s0 - 1).trail)) --s0;
    std::vector<std::string> w;
    for (size_t i = s0; i < k.size(); ++i) w.push_back(T(i).norm);
    // A question is never a command: "Can you send it?" asks someone.
    const bool question = T(k.size() - 1).trail.find('?') != std::string::npos;
    if (w[0] == "literally" && w.size() > 1) {
        // "Literally send it." -> the words themselves
        const bool cap = is_capitalized(T(s0).core);
        T(s0).removed = true;
        if (cap) capitalize(T(s0 + 1).core);
    } else if (!question) {
        const std::vector<size_t> keep = command_words(w, lang);
        std::vector<std::string> cw;
        for (size_t i : keep) cw.push_back(w[i]);
        const CommandMatch m = match_command(cw, lang);
        if (m.kind) {
            auto join = [&](const std::vector<size_t> &idx) {
                std::string out;
                for (size_t i : idx) out += (out.empty() ? "" : " ") + T(s0 + keep[i]).core;
                return out;
            };
            if (m.kind == VOCARET_COMMAND_UNDO && s0 > 0) {
                // "Ship it today. Scratch that." in one utterance: drop the
                // sentence before, nothing for the host to undo.
                size_t p0 = s0 - 1;
                while (p0 > 0 && !is_sentence_end(T(p0 - 1).trail)) --p0;
                for (size_t i = p0; i < k.size(); ++i) T(i).removed = true;
            } else {
                r.command = m.kind;
                r.command_target = join(m.target);
                r.command_replacement = join(m.replacement);
                for (size_t i = s0; i < k.size(); ++i)
                    r.command_said += (i > s0 ? " " : "") + T(i).lead + T(i).core + T(i).trail;
                for (size_t i = s0; i < k.size(); ++i) T(i).removed = true;
            }
        }
    }

    // 2. Inline line breaks and bullets between sentences.
    static const FormatWord en[] = {{{"new", "line"}, "\n", false},          {{"next", "line"}, "\n", false},
                                    {{"new", "paragraph"}, "\n\n", false},   {{"next", "paragraph"}, "\n\n", false},
                                    {{"bullet", "point"}, "\n", true},       {{"new", "bullet"}, "\n", true},
                                    {{"next", "bullet"}, "\n", true}};
    static const FormatWord de[] = {{{"neue", "zeile"}, "\n", false},
                                    {{"neuer", "absatz"}, "\n\n", false},
                                    {{"aufzählungspunkt"}, "\n", true},
                                    {{"neuer", "punkt"}, "\n", true}};
    k.clear();
    for (int i = 0; i < static_cast<int>(t.size()); ++i)
        if (!t[static_cast<size_t>(i)].removed && !t[static_cast<size_t>(i)].norm.empty()) k.push_back(i);
    const FormatWord *begin = lang == "de" ? de : en;
    const FormatWord *end = lang == "de" ? de + sizeof(de) / sizeof(de[0]) : en + sizeof(en) / sizeof(en[0]);
    for (size_t i = 0; i < k.size(); ++i) {
        for (const FormatWord *f = begin; f != end; ++f) {
            const size_t m = f->words.size();
            if (i + m > k.size()) continue;
            bool eq = true;
            size_t j = 0;
            for (const char *x : f->words) eq = eq && T(i + j++).norm == x;
            if (!eq) continue;
            // Only between sentences or clauses, so "a new line of laptops"
            // stays prose. At the very start a mark must follow ("New line.
            // Second point."; "Next line of the log" is prose). Bullets may
            // also open a run.
            const bool at_start = i == 0;
            const bool after_break = i > 0 && T(i - 1).trail.find_first_of(".,;:!?") != std::string::npos;
            // A comma after the phrase is not enough: "go to the next line, then save".
            const bool before_break = T(i + m - 1).trail.find_first_of(".!?") != std::string::npos;
            const bool marked_after = T(i + m - 1).trail.find_first_of(".,;:!?") != std::string::npos;
            if (!f->bullet && (at_start ? !marked_after : !after_break && !before_break)) continue;
            // "a bullet point per change", "einen neuen Punkt": a noun, not a command.
            if (f->bullet && i > 0 && !after_break &&
                any_of_words(T(i - 1).norm, {"a", "an", "the", "one", "each", "every", "per", "another", "this", "that",
                                             "ein", "einen", "einem", "einer", "eine", "der", "den", "dem", "jeden",
                                             "jeder", "pro"}))
                continue;
            if (i + m >= k.size()) continue; // nothing follows: the whole-sentence command (above) handles it
            for (size_t q = 0; q < m; ++q) T(i + q).removed = true;
            Tok &next = T(i + m);
            if (!at_start) {
                next.w.sep = f->sep;
                // A comma before a break is a pause, not punctuation.
                Tok &prev = T(i - 1);
                if (prev.trail == ",") prev.trail.clear();
            }
            if (f->bullet) next.lead = "- " + next.lead;
            capitalize(next.core);
            i += m - 1;
            break;
        }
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
    if (mask & kCleanSpokenSymbols) rule_spoken_symbols(t, l);
    if (mask & kCleanCommands) rule_commands(t, l, r);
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

bool starts_with_correction(const std::vector<Word> &words, const std::string &lang) {
    const std::string l = lang.size() >= 2 ? lang.substr(0, 2) : lang;
    std::vector<Tok> t(words.size());
    std::vector<int> k;
    for (size_t i = 0; i < words.size(); ++i) {
        t[i].w = words[i];
        split_tok(t[i]);
        if (k.empty() && is_filler(t[i].norm, l)) continue; // "Uh, no wait, ..."
        k.push_back(static_cast<int>(i));
    }
    const Cue *cue = match_cue(t, k, 0, l);
    return cue && cue->strong && cue->cross && k.size() > cue->words.size();
}

} // namespace vocaret
