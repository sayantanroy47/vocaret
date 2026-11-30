// Cleanup stage (src/cleanup.cpp): a table of cases per language covering
// each rule and its traps, plus the event-level behaviour (verbatim text,
// removed words kept with VOCARET_WORD_FLAG_REMOVED) on the fake backend.
//
// Input syntax: words separated by spaces; "<gap>" between two words adds a
// 300 ms pause there (words are 300 ms long with 50 ms gaps otherwise);
// a word ending in "@low" gets confidence 0.3.
#include "test_util.h"

#include "cleanup.h"
#include "text.h"
#include "vocabfix.h"

namespace {

constexpr uint32_t D = VOCARET_CLEANUP_DEFAULT;
// The rules before self-correction and spoken symbols became default.
constexpr uint32_t BASE = vocaret::kCleanFillers | vocaret::kCleanRepeats | vocaret::kCleanHygiene;
constexpr uint32_t SC = BASE | vocaret::kCleanSelfCorrection;
constexpr uint32_t SYM = BASE | vocaret::kCleanSpokenSymbols;
constexpr uint32_t SP = vocaret::kCleanHygiene | vocaret::kCleanSpokenPunctuation;
constexpr uint32_t NUM = vocaret::kCleanHygiene | vocaret::kCleanNumbers;

struct Case {
    const char *lang;
    uint32_t mask;
    const char *in;
    const char *out;
};

const Case kCases[] = {
    // ---------------------------------------------------------------- en
    // fillers
    {"en", D, "Um, I think we should go.", "I think we should go."},
    {"en", D, "So, um, I think we should, uh, move the meeting to Friday.", "So, I think we should move the meeting to Friday."},
    {"en", D, "Uh, the build is broken.", "The build is broken."},
    {"en", D, "The build is, uhm, broken again.", "The build is broken again."},
    {"en", D, "I was, er, late.", "I was late."},
    {"en", D, "Hmm, let me check.", "Let me check."},
    {"en", D, "Mhm, yes, that works.", "Yes, that works."},
    {"en", D, "I bought an umbrella.", "I bought an umbrella."},
    {"en", D, "Ummm, okay.", "Okay."},
    {"en", D, "Uhhh I don't know.", "I don't know."},
    {"en", D, "We need to, um.", "We need to."},
    {"en", D, "Erm, what?", "What?"},
    {"en", D, "Hmmm.", ""},
    {"en", D, "The error code was er 404.", "The error code was 404."},
    {"en", D, "Yes, uh, I agree.", "Yes, I agree."},
    {"en", D, "And, um, then we left.", "And then we left."},
    {"en", D, "Well, um, that's fine.", "Well, that's fine."},
    {"en", D, "It costs, uh, twenty dollars.", "It costs twenty dollars."},
    {"en", D, "Mm-hmm, sure.", "Sure."},
    {"en", D, "The drum um sounds good.", "The drum sounds good."},
    {"en", D, "Hm. Okay then.", "Okay then."},
    {"en", D, "First, uh, second.", "First, second."},
    {"en", D, "Uh. The plan works.", "The plan works."},
    {"en", D, "Um, uh, we start now.", "We start now."},
    {"en", D, "We start, um, now, uh.", "We start now."},
    {"en", D, "Okay. Um, the next point.", "Okay. The next point."},
    {"en", D, "Ask Erm about it.", "Ask about it."},
    {"en", D, "The UM department called.", "The UM department called."},
    {"en", D, "Humor is important.", "Humor is important."},
    {"en", D, "Herbs, uh, and spices.", "Herbs, and spices."},
    // repeats
    {"en", D, "I I think so.", "I think so."},
    {"en", D, "We should we should go now.", "We should go now."},
    {"en", D, "the the meeting is today", "the meeting is today"},
    {"en", D, "It was very very good.", "It was very very good."},
    {"en", D, "Bye bye.", "Bye bye."},
    {"en", D, "No no, that's wrong.", "No no, that's wrong."},
    {"en", D, "I think that that is correct.", "I think that that is correct."},
    {"en", D, "He had had enough.", "He had had enough."},
    {"en", D, "What it is is a problem.", "What it is is a problem."},
    {"en", D, "The the the problem is big.", "The problem is big."},
    {"en", D, "Can you can you hear me?", "Can you hear me?"},
    {"en", D, "Yes. Yes.", "Yes. Yes."},
    {"en", D, "I, I think so.", "I, I think so."},
    {"en", D, "We need, we need more time.", "We need more time."},
    {"en", D, "Really really nice.", "Really really nice."},
    {"en", D, "a a problem", "a problem"},
    {"en", D, "Go to to the store.", "Go to the store."},
    {"en", D, "Ha ha, very funny.", "Ha ha, very funny."},
    {"en", D, "I said that <gap> that is fine.", "I said that is fine."},
    {"en", D, "I said that@low that is fine.", "I said that is fine."},
    {"en", D, "Go go go!", "Go go go!"},
    {"en", D, "I uh I think so.", "I think so."},
    {"en", D, "Let's go to the the park.", "Let's go to the park."},
    {"en", D, "We will see. We will see.", "We will see. We will see."},
    // hygiene
    {"en", D, "We did it,, finally.", "We did it, finally."},
    {"en", D, "Done..", "Done."},
    {"en", D, "Wait...", "Wait..."},
    {"en", D, "Really?!", "Really?!"},
    {"en", D, "\"Um, hello,\" she said.", "\"Hello,\" she said."},
    // self-correction
    {"en", BASE, "Send it to Tom, no wait, to Jerry.", "Send it to Tom, no wait, to Jerry."},
    {"en", D, "Send it to Tom, no wait, to Jerry.", "Send it to Jerry."},
    // ... as engines punctuate it: a full stop before the cue, or inside it
    {"en", SC, "Meet on Tuesday. No, wait, on Wednesday.", "Meet on Wednesday."},
    {"en", SC, "Let's move sessions to Redis. No, wait, actually Postgres.", "Let's move sessions to Postgres."},
    {"en", SC, "Meet on Tuesday. No. Wait. On Wednesday.", "Meet on Wednesday."},
    // weak cues need a pause and a parallel repair
    {"en", SC, "Set the timeout to 30 seconds, sorry, 60 seconds.", "Set the timeout to 60 seconds."},
    {"en", SC, "Set the timeout to thirty <gap> sorry sixty seconds.", "Set the timeout to sixty seconds."},
    {"en", SC, "Sorry, I'm late.", "Sorry, I'm late."},
    {"en", SC, "I'm sorry, John left.", "I'm sorry, John left."},
    {"en", SC, "It works, actually, pretty well.", "It works, actually, pretty well."},
    // an answer to a question is not a correction
    {"en", SC, "Is it ready? No wait, not yet.", "Is it ready? No wait, not yet."},
    {"en", SC, "Did it pass? No, no, it failed.", "Did it pass? No, no, it failed."},
    // "scratch that" opening a sentence drops the previous one
    {"en", SC, "Ship it today. Scratch that, ship it tomorrow.", "Ship it tomorrow."},
    {"en", SC, "Send it to Tom, no wait, to Jerry.", "Send it to Jerry."},
    {"en", SC, "Move the store to Redis, no wait, actually Postgres, and update the hook.", "Move the store to Postgres, and update the hook."},
    {"en", SC, "It is actually fine.", "It is actually fine."},
    {"en", SC, "Meet at three, I mean four.", "Meet at four."},
    {"en", SC, "No wait, that's fine.", "No wait, that's fine."},
    {"en", SC, "Book the flight, sorry I mean the train.", "Book the train."},
    // words that are prose most of the time delete nothing ...
    {"en", SC, "That's not what I meant to say.", "That's not what I meant to say."},
    {"en", SC, "The thing I meant is simple.", "The thing I meant is simple."},
    {"en", SC, "We finished. I meant the other one.", "We finished. I meant the other one."},
    {"en", SC, "The correction was approved.", "The correction was approved."},
    {"en", SC, "I sent a correction. The team agreed.", "I sent a correction. The team agreed."},
    {"en", SC, "It broke. Oops, I forgot the attachment.", "It broke. Oops, I forgot the attachment."},
    // ... and still correct, like the other weak cues, after a pause before a parallel repair
    {"en", SC, "Meet at three, I meant four.", "Meet at four."},
    {"en", SC, "Send it to Tom, correction, Jerry.", "Send it to Jerry."},
    // the replaced words are the ones that parallel the repair, not as many as its head
    {"en", SC, "Ask Bob, no wait, Alice Smith.", "Ask Alice Smith."},
    {"en", SC, "Go left, no wait, right.", "Go right."},
    // a single letter is a word, a drawn-out one a hesitation
    {"en", D, "The room is 5 m long.", "The room is 5 m long."},
    {"en", D, "Option M is best.", "Option M is best."},
    {"en", D, "Mm, the room is long.", "The room is long."},
    // spoken symbols
    {"en", SYM, "Open source slash components slash app dot tsx.", "Open source/components/app.tsx."},
    {"en", SYM, "cd dot dot slash lib", "cd ../lib"},
    {"en", SYM, "Edit the dot env file.", "Edit the .env file."},
    {"en", SYM, "Run npm test dash dash watch.", "Run npm test --watch."},
    {"en", SYM, "Run npm test dash, dash, watch.", "Run npm test --watch."},
    {"en", SYM, "Run git commit dash m.", "Run git commit -m."},
    {"en", SYM, "Try ls minus la.", "Try ls -la."},
    {"en", SYM, "Type slash review please.", "Type /review please."},
    {"en", SYM, "Type slash /review now.", "Type /review now."},
    {"en", SYM, "Check the payments dash service logs.", "Check the payments-service logs."},
    {"en", SYM, "Use snake underscore case.", "Use snake_case."},
    {"en", SYM, "Add a dash of salt.", "Add a dash of salt."},
    {"en", SYM, "Five minus two is three.", "Five minus two is three."},
    {"en", SYM, "Revenue minus costs equals profit.", "Revenue minus costs equals profit."},
    {"en", SYM, "Run rm minus rf build.", "Run rm -rf build."},
    {"en", SYM, "Use a slash.", "Use a slash."},
    {"en", SYM, "It ends with a dot.", "It ends with a dot."},
    // the repeat rule keeps doubled symbols for it
    {"en", D, "Run npm test dash dash watch.", "Run npm test --watch."},
    {"en", BASE, "dash dash watch", "dash dash watch"},
    // German verbs do not glue onto a path ("Tippe /compact", not "Tippe/compact")
    {"de", D, "Tippe slash compact.", "Tippe /compact."},
    {"de", D, "Der Befehl lautet slash compact.", "Der Befehl lautet /compact."},
    {"de", D, "Öffne die Datei source slash app dot tsx.", "Öffne die Datei source/app.tsx."},
    // spoken punctuation (opt-in)
    {"en", D, "Hello comma how are you", "Hello comma how are you"},
    {"en", SP, "Hello comma how are you question mark", "Hello, how are you?"},
    {"en", SP, "First line new line second line", "First line\nSecond line"},
    {"en", SP, "That's it period", "That's it."},
    {"en", SP, "Dear Sam comma new paragraph thanks", "Dear Sam,\n\nThanks"},
    {"en", SP, "Stop exclamation mark", "Stop!"},
    // numbers (opt-in)
    {"en", NUM, "twenty five percent", "25%"},
    {"en", NUM, "It costs three hundred and forty dollars.", "It costs 340 dollars."},
    {"en", NUM, "one of them", "one of them"},
    {"en", NUM, "We have twenty-one days.", "We have 21 days."},
    {"en", NUM, "in two thousand twenty six", "in 2026"},
    {"en", NUM, "five percent", "5%"},
    {"en", NUM, "I have five apples.", "I have five apples."},
    {"en", NUM, "fifteen servers", "15 servers"},
    {"en", D, "twenty five percent", "twenty five percent"},

    // ---------------------------------------------------------------- de
    // fillers
    {"de", D, "Äh, ich glaube, das passt.", "Ich glaube, das passt."},
    {"de", D, "Also, ähm, wir sollten gehen.", "Also, wir sollten gehen."},
    {"de", D, "Der Build ist, öhm, kaputt.", "Der Build ist kaputt."},
    {"de", D, "Ich gehe um acht Uhr los.", "Ich gehe um acht Uhr los."},
    {"de", D, "Er kommt morgen.", "Er kommt morgen."},
    {"de", D, "Hm, das ist schwierig.", "Das ist schwierig."},
    {"de", D, "Ähhh, ja.", "Ja."},
    {"de", D, "Öh, der Server läuft.", "Der Server läuft."},
    {"de", D, "Wir müssen, äh.", "Wir müssen."},
    {"de", D, "Das ist ein Umweg.", "Das ist ein Umweg."},
    {"de", D, "Um zu gewinnen, äh, müssen wir trainieren.", "Um zu gewinnen, müssen wir trainieren."},
    {"de", D, "Mhm, genau.", "Genau."},
    {"de", D, "Hmm. Gut.", "Gut."},
    {"de", D, "Äh. Der Plan steht.", "Der Plan steht."},
    {"de", D, "Ähm, ähm, wir fangen an.", "Wir fangen an."},
    {"de", D, "Ich habe, ähm, keine Zeit.", "Ich habe keine Zeit."},
    {"de", D, "Wir fahren um, äh, acht Uhr.", "Wir fahren um acht Uhr."},
    {"de", D, "Das ist ein, öh, Problem.", "Das ist ein Problem."},
    {"de", D, "Er sagt, äh, dass es geht.", "Er sagt, dass es geht."},
    {"de", D, "Wir müssen, hm, schneller werden.", "Wir müssen schneller werden."},
    {"de", D, "Öhm, öhm.", ""},
    {"de", D, "Das Problem ist ähm gelöst.", "Das Problem ist gelöst."},
    {"de", D, "Ähm.", ""},
    {"de", D, "Der Bild ist um schon wieder kaputt.", "Der Bild ist um schon wieder kaputt."},
    {"de", D, "Um acht, äh, fahren wir.", "Um acht, fahren wir."},
    {"de", D, "Er, äh, kommt später.", "Er kommt später."},
    {"de", D, "Ähnlich wie gestern.", "Ähnlich wie gestern."},
    {"de", D, "Öhmm, wo war ich?", "Wo war ich?"},
    {"de", D, "Gut. Ähm, die Katze schläft.", "Gut. Die Katze schläft."},
    {"de", D, "Hm, äh, ja.", "Ja."},
    // repeats
    {"de", D, "Der der Server ist down.", "Der Server ist down."},
    {"de", D, "Ich ich weiß es nicht.", "Ich weiß es nicht."},
    {"de", D, "Nein nein, das stimmt nicht.", "Nein nein, das stimmt nicht."},
    {"de", D, "Ja ja, schon gut.", "Ja ja, schon gut."},
    {"de", D, "Die Frau, die die Tür öffnet.", "Die Frau, die die Tür öffnet."},
    {"de", D, "Wir sollten wir sollten gehen.", "Wir sollten gehen."},
    {"de", D, "Das ist sehr sehr gut.", "Das ist sehr sehr gut."},
    {"de", D, "Er hat hat gesagt.", "Er hat gesagt."},
    {"de", D, "Ist, ist das richtig?", "Ist, ist das richtig?"},
    {"de", D, "Das das ist gut.", "Das ist gut."},
    {"de", D, "Ich sage, dass das das Beste ist.", "Ich sage, dass das das Beste ist."},
    {"de", D, "Und und dann?", "Und dann?"},
    {"de", D, "Tschüss tschüss!", "Tschüss tschüss!"},
    {"de", D, "Ich glaube die <gap> die Lösung ist gut.", "Ich glaube die Lösung ist gut."},
    {"de", D, "Danke. Danke.", "Danke. Danke."},
    {"de", D, "Wir brauchen mehr mehr Zeit.", "Wir brauchen mehr mehr Zeit."},
    {"de", D, "Können Sie können Sie mich hören?", "Können Sie mich hören?"},
    {"de", D, "Wir wir wir fangen an.", "Wir fangen an."},
    {"de", D, "Das ist ist falsch.", "Das ist falsch."},
    {"de", D, "Ich ähm ich komme.", "Ich komme."},
    // hygiene
    {"de", D, "Äh, der Hund bellt.", "Der Hund bellt."},
    {"de", D, "Das ist,, gut.", "Das ist, gut."},
    {"de", D, "Wirklich?!", "Wirklich?!"},
    {"de", D, "Na ja...", "Na ja..."},
    // self-correction (opt-in)
    {"de", BASE, "Schick es an Tom, nein warte, an Jerry.", "Schick es an Tom, nein warte, an Jerry."},
    {"de", SC, "Wir treffen uns am Dienstag. Nein, warte, am Mittwoch.", "Wir treffen uns am Mittwoch."},
    {"de", SC, "Schick es an Tom, nein warte, an Jerry.", "Schick es an Jerry."},
    {"de", SC, "Nimm Redis, nein warte, doch Postgres.", "Nimm Postgres."},
    {"de", SC, "Wir treffen uns um drei, ich meine vier.", "Wir treffen uns um vier."},
    {"de", SC, "Ich meine, das ist gut.", "Ich meine, das ist gut."},
    {"de", SC, "Die Korrektur wurde genehmigt.", "Die Korrektur wurde genehmigt."},
    // spoken punctuation (opt-in)
    {"de", SP, "Hallo Komma wie geht's Fragezeichen", "Hallo, wie geht's?"},
    {"de", SP, "Erste Zeile neue Zeile zweite Zeile", "Erste Zeile\nZweite Zeile"},
    {"de", SP, "Das ist alles Punkt", "Das ist alles."},
    {"de", SP, "Achtung Ausrufezeichen", "Achtung!"},
    {"de", SP, "Liebe Anna Komma neuer Absatz danke", "Liebe Anna,\n\nDanke"},
    {"de", D, "Der Punkt ist wichtig.", "Der Punkt ist wichtig."},
    // numbers (opt-in)
    {"de", NUM, "fünfundzwanzig Prozent", "25%"},
    {"de", NUM, "Es kostet dreihundertvierzig Euro.", "Es kostet 340 Euro."},
    {"de", NUM, "Ich habe drei Äpfel.", "Ich habe drei Äpfel."},
    {"de", NUM, "zweitausendsechsundzwanzig", "2026"},
    {"de", NUM, "Ein Mann kam.", "Ein Mann kam."},
    {"de", NUM, "zwölf Prozent", "12%"},
    {"de", NUM, "Wir brauchen fünfzehn Server.", "Wir brauchen 15 Server."},
    {"de", NUM, "am einundzwanzigsten Mai", "am einundzwanzigsten Mai"},
    {"de", NUM, "dreizehn", "13"},
    {"de", NUM, "Wir achten darauf.", "Wir achten darauf."},
    // language-neutral session (no language rules for um/er)
    {"fr", D, "Euh, um, voilà.", "Euh, um, voilà."},
    {"fr", D, "Hmm, d'accord.", "D'accord."},
};

std::vector<vocaret::Word> make_words(const std::string &in) {
    std::vector<vocaret::Word> out;
    int32_t t = 0;
    bool gap = false;
    for (auto &w : vocaret::split_words(in)) {
        if (w.text == "<gap>") {
            gap = true;
            continue;
        }
        if (gap) t += 300;
        gap = false;
        vocaret::Word x = w;
        const std::string low = "@low";
        if (x.text.size() > low.size() && x.text.compare(x.text.size() - low.size(), low.size(), low) == 0) {
            x.text.resize(x.text.size() - low.size());
            x.conf = 0.3f;
        } else {
            x.conf = 0.9f;
        }
        x.t0_ms = t;
        x.t1_ms = t + 300;
        t += 350;
        if (!out.empty() && x.sep.empty()) x.sep = " ";
        out.push_back(x);
    }
    vocaret::fill_norms(out);
    return out;
}

void test_table() {
    int en = 0, de = 0, failed = 0;
    for (const Case &c : kCases) {
        std::vector<vocaret::Word> w = make_words(c.in);
        const vocaret::CleanupResult r = vocaret::cleanup_words(w, c.mask, c.lang);
        const std::string got = vocaret::join_words(r.kept);
        if (got != c.out) {
            std::fprintf(stderr, "[%s 0x%x] '%s'\n   got      '%s'\n   expected '%s'\n", c.lang, c.mask, c.in,
                         got.c_str(), c.out);
            ++failed;
        }
        // Every input word comes back in `all`, removed ones flagged.
        size_t removed = 0;
        for (const auto &x : r.all)
            if (x.flags & VOCARET_WORD_FLAG_REMOVED) ++removed;
        CHECK_EQ(r.all.size(), w.size());
        CHECK_EQ(removed + r.kept.size(), w.size());
        if (std::string(c.lang) == "en") ++en;
        if (std::string(c.lang) == "de") ++de;
    }
    std::printf("cleanup table: %d en + %d de cases, %d failed\n", en, de, failed);
    CHECK(failed == 0);
    CHECK(en >= 60 && de >= 60);
}

// End to end on the fake backend: text cleaned, verbatim kept, removed words
// flagged, transcript built; VOCARET_CLEANUP_OFF leaves the text alone.
void test_events() {
    for (const uint32_t mask : {0u, VOCARET_CLEANUP_OFF}) {
        t::Engine eng;
        eng.load("m", "fake:uh I I think um we should go now and then we stop");
        vocaret_session_config c = t::session_config();
        c.partials = 0;
        c.word_details = 1;
        c.cleanup = mask;
        vocaret_session *s = t::open(eng.e, c);
        std::vector<float> a = t::tone(2.5);
        t::append(a, t::silence(1.0));
        t::push_all(s, a);
        vocaret_session_finish(s);
        bool got = false;
        const double end = t::now_ms() + 10000;
        while (t::now_ms() < end) {
            vocaret_event *e = nullptr;
            if (vocaret_session_poll(s, 50, &e) != VOCARET_OK || !e) continue;
            const bool done = e->kind == VOCARET_EVENT_FINISHED;
            if (e->kind == VOCARET_EVENT_FINAL && e->text[0]) {
                got = true;
                std::printf("cleanup 0x%x: text '%s' verbatim '%s' transcript '%s'\n", mask, e->text, e->verbatim_text,
                            e->transcript);
                CHECK(e->struct_size >= offsetof(vocaret_event, transcript) + sizeof(e->transcript));
                CHECK(std::string(e->transcript) == e->text);
                CHECK(e->join == VOCARET_JOIN_FIRST);
                uint32_t removed = 0;
                for (uint32_t i = 0; i < e->word_count; ++i)
                    if (e->words[i].flags & VOCARET_WORD_FLAG_REMOVED) ++removed;
                if (mask == 0) {
                    CHECK(std::string(e->text).find("uh") == std::string::npos);
                    CHECK(std::string(e->text).find("I I") == std::string::npos);
                    CHECK(std::string(e->verbatim_text).find("uh") != std::string::npos);
                    CHECK(removed >= 2);
                } else {
                    CHECK(std::string(e->text) == e->verbatim_text);
                    CHECK(removed == 0);
                }
            }
            vocaret_event_free(e);
            if (done) break;
        }
        CHECK(got);
        vocaret_session_close(s);
    }
    // Unknown bits are rejected.
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session_config c = t::session_config();
    c.cleanup = 0x100;
    vocaret_session *s = nullptr;
    CHECK_ST(vocaret_session_open(eng.e, &c, &s), VOCARET_ERR_INVALID_CONFIG);
}

struct Final {
    std::string text, transcript;
    uint32_t join = 0;
    size_t stable = 0, words = 0;
};

// Runs `spec` on tone utterances of the given lengths (seconds), each
// followed by 1.2 s of silence, and returns the FINALs.
std::vector<Final> run_finals(const char *spec, std::initializer_list<double> utts, uint32_t cleanup,
                              int guard = 1) {
    t::Engine eng;
    eng.load("m", spec);
    vocaret_session_config c = t::session_config();
    c.partials = 0;
    c.word_details = 1;
    c.cleanup = cleanup;
    c.suppress_hallucinations = guard;
    vocaret_session *s = t::open(eng.e, c);
    std::vector<float> a;
    for (double sec : utts) {
        t::append(a, t::tone(sec));
        t::append(a, t::silence(1.2));
    }
    t::push_all(s, a);
    vocaret_session_finish(s);
    std::vector<Final> out;
    const double end = t::now_ms() + 15000;
    while (t::now_ms() < end) {
        vocaret_event *e = nullptr;
        if (vocaret_session_poll(s, 50, &e) != VOCARET_OK || !e) continue;
        const bool done = e->kind == VOCARET_EVENT_FINISHED;
        if (e->kind == VOCARET_EVENT_FINAL)
            out.push_back({e->text, e->transcript, e->join, e->transcript_stable_bytes, e->word_count});
        vocaret_event_free(e);
        if (done) break;
    }
    vocaret_session_close(s);
    return out;
}

// "Meet on Tuesday." <pause> "No, wait, on Wednesday.": the second FINAL
// replaces the first; without self-correction it is just the next sentence.
void test_correction_across_utterances() {
    const char *spec = "fake:Meet on Tuesday. | No, wait, on Wednesday.";
    std::vector<Final> f = run_finals(spec, {0.75, 1.0}, VOCARET_CLEANUP_DEFAULT);
    for (const auto &x : f)
        std::printf("replace: join %u text '%s' transcript '%s' stable %zu words %zu\n", x.join, x.text.c_str(),
                    x.transcript.c_str(), x.stable, x.words);
    REQUIRE(f.size() == 2);
    CHECK(f[0].text == "Meet on Tuesday.");
    CHECK_EQ(f[0].join, VOCARET_JOIN_FIRST);
    CHECK_EQ(f[0].stable, 0u); // the next FINAL may still correct it
    CHECK(f[1].text == "Meet on Wednesday.");
    CHECK_EQ(f[1].join, VOCARET_JOIN_REPLACE);
    CHECK(f[1].transcript == "Meet on Wednesday.");
    CHECK_EQ(f[1].words, 7u); // both utterances' words, the replaced ones flagged removed

    f = run_finals(spec, {0.75, 1.0}, VOCARET_CLEANUP_FILLERS | VOCARET_CLEANUP_REPEATS | VOCARET_CLEANUP_HYGIENE);
    REQUIRE(f.size() == 2);
    CHECK_EQ(f[1].join, VOCARET_JOIN_SENTENCE);
    CHECK(f[1].transcript == "Meet on Tuesday. No, wait, on Wednesday.");
    CHECK_EQ(f[1].stable, std::string("Meet on Tuesday. No, wait, on Wednesday").size());

    // A plain next sentence is not a correction, and an earlier FINAL is
    // never reached through a later one.
    f = run_finals("fake:Use Redis. | Then ship it. | No wait, Postgres.", {0.5, 0.75, 0.75}, VOCARET_CLEANUP_DEFAULT);
    REQUIRE(f.size() == 3);
    CHECK_EQ(f[1].join, VOCARET_JOIN_SENTENCE);
    CHECK_EQ(f[2].join, VOCARET_JOIN_REPLACE);
    CHECK(f[2].transcript == "Use Redis. Then ship Postgres.");
}

// Short utterances where every word is unsure produce no text (guard on).
void test_noise() {
    std::vector<Final> f = run_finals("fake:conf=0.3:hmm yes", {0.5}, VOCARET_CLEANUP_DEFAULT);
    REQUIRE(f.size() == 1);
    CHECK(f[0].text.empty());
    CHECK_EQ(f[0].join, VOCARET_JOIN_NONE);
    f = run_finals("fake:conf=0.3:hmm yes", {0.5}, VOCARET_CLEANUP_DEFAULT, 0);
    REQUIRE(f.size() == 1);
    CHECK(!f[0].text.empty());
    // Sure words survive, and so do longer unsure utterances.
    f = run_finals("fake:conf=0.3:we should ship it today", {1.25}, VOCARET_CLEANUP_DEFAULT);
    REQUIRE(f.size() == 1);
    CHECK(!f[0].text.empty());
}

// Voice commands: only a whole last sentence is one; its words leave the text.
void test_commands() {
    struct C {
        const char *lang, *in, *text;
        uint32_t command;
        const char *target, *replacement;
    };
    const C cases[] = {
        {"en", "Replace use state with use reducer.", "", VOCARET_COMMAND_REPLACE, "use state", "use reducer"},
        {"en", "Change cache to Redis.", "", VOCARET_COMMAND_REPLACE, "cache", "Redis"},
        {"en", "Change the word colour to color.", "", VOCARET_COMMAND_REPLACE, "colour", "color"},
        {"en", "Use the cache for sessions. Replace cache with Redis.", "Use the cache for sessions.", VOCARET_COMMAND_REPLACE, "cache", "Redis"},
        {"en", "Swap staging for production.", "", VOCARET_COMMAND_REPLACE, "staging", "production"},
        {"en", "Delete the word quickly.", "", VOCARET_COMMAND_DELETE, "quickly", ""},
        {"en", "Delete the last word.", "", VOCARET_COMMAND_DELETE_LAST_WORD, "", ""},
        {"en", "Remove the last sentence.", "", VOCARET_COMMAND_DELETE_LAST_SENTENCE, "", ""},
        {"en", "New line.", "", VOCARET_COMMAND_NEW_LINE, "", ""},
        {"en", "New paragraph.", "", VOCARET_COMMAND_NEW_PARAGRAPH, "", ""},
        {"en", "Scratch that.", "", VOCARET_COMMAND_UNDO, "", ""},
        {"en", "Ship it today. Scratch that.", "", 0, "", ""}, // within one utterance: just drop the sentence
        {"en", "Run the tests, update the changelog and ping the planner. Make that a numbered list.",
         "Run the tests, update the changelog and ping the planner.", VOCARET_COMMAND_NUMBERED_LIST, "", ""},
        {"en", "Make it a bulleted list.", "", VOCARET_COMMAND_BULLET_LIST, "", ""},
        {"en", "Looks good. Send it.", "Looks good.", VOCARET_COMMAND_SEND, "", ""},
        {"en", "Clear everything.", "", VOCARET_COMMAND_CLEAR, "", ""},
        // politeness and other phrasings
        {"en", "Please send it.", "", VOCARET_COMMAND_SEND, "", ""},
        {"en", "New line, please.", "", VOCARET_COMMAND_NEW_LINE, "", ""},
        {"en", "Start a new paragraph.", "", VOCARET_COMMAND_NEW_PARAGRAPH, "", ""},
        {"en", "Take that back.", "", VOCARET_COMMAND_UNDO, "", ""},
        {"en", "Delete the previous word.", "", VOCARET_COMMAND_DELETE_LAST_WORD, "", ""},
        {"en", "Remove that sentence.", "", VOCARET_COMMAND_DELETE_LAST_SENTENCE, "", ""},
        {"en", "Turn these into bullets.", "", VOCARET_COMMAND_BULLET_LIST, "", ""},
        {"en", "Number those points.", "", VOCARET_COMMAND_NUMBERED_LIST, "", ""},
        {"en", "Clear the whole message.", "", VOCARET_COMMAND_CLEAR, "", ""},
        {"en", "Delete the phrase by the way.", "", VOCARET_COMMAND_DELETE, "by the way", ""},
        // instructions to the reader that use the same verbs: dictated
        {"en", "Change the cache to Redis.", "Change the cache to Redis.", 0, "", ""},
        {"en", "The timeout is too short. Change the timeout to thirty seconds.",
         "The timeout is too short. Change the timeout to thirty seconds.", 0, "", ""},
        {"en", "Remove it from the list.", "Remove it from the list.", 0, "", ""},
        {"en", "Remove the feature flag.", "Remove the feature flag.", 0, "", ""},
        {"en", "Replace dollars with euros in the pricing table.", "Replace dollars with euros in the pricing table.", 0, "", ""},
        {"en", "Make it a list of the open issues.", "Make it a list of the open issues.", 0, "", ""},
        {"en", "Can you send it?", "Can you send it?", 0, "", ""},
        {"en", "Next line of the log, please.", "Next line of the log, please.", 0, "", ""},
        {"en", "Add a heading for each version and a bullet point per change.",
         "Add a heading for each version and a bullet point per change.", 0, "", ""},
        // dictation, not commands
        {"en", "We should send it after review.", "We should send it after review.", 0, "", ""},
        {"en", "Send it. And then wait for review.", "Send it. And then wait for review.", 0, "", ""},
        {"en", "Literally send it.", "Send it.", 0, "", ""},
        {"en", "Please replace the old logo with the new one on the landing page.",
         "Please replace the old logo with the new one on the landing page.", 0, "", ""},
        // inline formatting between sentences
        {"en", "First point. New line. Second point.", "First point.\nSecond point.", 0, "", ""},
        {"en", "Intro. New paragraph. Details follow.", "Intro.\n\nDetails follow.", 0, "", ""},
        {"en", "Todo bullet point fix the tests bullet point update the changelog", "Todo\n- Fix the tests\n- Update the changelog", 0, "", ""},
        {"en", "We launched a new line of laptops.", "We launched a new line of laptops.", 0, "", ""},
        {"en", "Go to the next line, then save.", "Go to the next line, then save.", 0, "", ""},
        // German
        {"de", "Ersetze Redis durch Postgres.", "", VOCARET_COMMAND_REPLACE, "Redis", "Postgres"},
        {"de", "Neue Zeile.", "", VOCARET_COMMAND_NEW_LINE, "", ""},
        {"de", "Das passt. Abschicken.", "Das passt.", VOCARET_COMMAND_SEND, "", ""},
        {"de", "Neue Zeile bitte.", "", VOCARET_COMMAND_NEW_LINE, "", ""},
        {"de", "Lösch das letzte Wort.", "", VOCARET_COMMAND_DELETE_LAST_WORD, "", ""},
        {"de", "Entferne den Satz davor.", "", VOCARET_COMMAND_DELETE_LAST_SENTENCE, "", ""},
        {"de", "Mach das zu einer nummerierten Liste.", "", VOCARET_COMMAND_NUMBERED_LIST, "", ""},
        {"de", "Tausche Bob gegen Alice aus.", "", VOCARET_COMMAND_REPLACE, "Bob", "Alice"},
        {"de", "Lösch bitte das Wort dringend.", "", VOCARET_COMMAND_DELETE, "dringend", ""},
        {"de", "Ändere den Timeout zu dreißig Sekunden.", "Ändere den Timeout zu dreißig Sekunden.", 0, "", ""},
        {"de", "Lösche die alten Logs.", "Lösche die alten Logs.", 0, "", ""},
    };
    int failed = 0;
    for (const C &c : cases) {
        const vocaret::CleanupResult r = vocaret::cleanup_words(make_words(c.in), D, c.lang);
        const std::string got = vocaret::join_words(r.kept);
        if (got != c.text || r.command != c.command || r.command_target != c.target ||
            r.command_replacement != c.replacement) {
            std::fprintf(stderr, "[%s] '%s'\n   got      '%s' cmd %u '%s' -> '%s'\n   expected '%s' cmd %u '%s' -> '%s'\n",
                         c.lang, c.in, got.c_str(), r.command, r.command_target.c_str(), r.command_replacement.c_str(),
                         c.text, c.command, c.target, c.replacement);
            ++failed;
        }
        if (r.command) CHECK(!r.command_said.empty());
    }
    std::printf("commands: %zu cases, %d failed\n", sizeof(cases) / sizeof(cases[0]), failed);
    CHECK(failed == 0);
    // Commands off: everything is dictation.
    const auto off = vocaret::cleanup_words(make_words("Send it."), D & ~vocaret::kCleanCommands, "en");
    CHECK(off.command == 0 && vocaret::join_words(off.kept) == "Send it.");
}

// What was heard where a stage rewrote a word, for one-click alternatives.
void test_originals() {
    auto originals = [](const char *in, uint32_t mask) {
        std::string out;
        for (const auto &w : vocaret::cleanup_words(make_words(in), mask, "en").kept)
            if (!w.original.empty()) out += (out.empty() ? "" : " | ") + w.text + " <- " + w.original;
        return out;
    };
    auto expect = [](const std::string &got, const char *want) {
        if (got != want) std::fprintf(stderr, "originals: got '%s' expected '%s'\n", got.c_str(), want);
        CHECK(got == want);
    };
    expect(originals("Move it to Redis, no wait, actually Postgres.", D),
           "Postgres. <- Redis, no wait, actually Postgres");
    expect(originals("Open source slash app dot tsx.", D), "source/app.tsx. <- source slash app dot tsx");
    std::vector<vocaret::Word> w = make_words("Move the data to post grace today.");
    vocaret::correct_vocabulary(w, {"Postgres"});
    std::string got;
    for (const auto &x : w)
        if (!x.original.empty()) got = x.text + " <- " + x.original;
    expect(got, "Postgres <- post grace");
}

// The session re-runs the previous FINAL with one that opens with a
// correction cue; only strong cues that may cross sentences qualify.
void test_correction_cue() {
    auto starts = [](const char *s) { return vocaret::starts_with_correction(make_words(s), "en"); };
    CHECK(starts("No wait, actually Postgres."));
    CHECK(starts("Uh, no wait, on Wednesday."));
    CHECK(starts("No, wait. On Wednesday."));
    CHECK(!starts("No wait."));          // nothing to repair with
    CHECK(!starts("Sorry, I'm late."));  // weak cue
    CHECK(!starts("No, no, it failed.")); // an answer
    CHECK(!starts("Let's use Postgres."));
    CHECK(!starts("I meant to tell you earlier.")); // ordinary sentences: the previous FINAL stays
    CHECK(!starts("Oops, I forgot the attachment."));
    CHECK(!starts("Correction officers went on strike."));
    CHECK(vocaret::starts_with_correction(make_words("Nein, warte, am Mittwoch."), "de"));
}

// Vocabulary correction: spelling and sound for unsure words, sound-alike
// splits even when sure, never across a function word.
void test_vocabulary() {
    const std::vector<std::string> vocab = {"Redis", "Postgres", "kubectl"};
    auto fix = [&](const char *s) {
        std::vector<vocaret::Word> w = make_words(s); // conf 0.9, "@low" 0.3
        vocaret::correct_vocabulary(w, vocab);
        return vocaret::join_words(w);
    };
    auto expect = [&](const char *in, const char *out) {
        const std::string got = fix(in);
        if (got != out) std::fprintf(stderr, "vocab '%s'\n   got      '%s'\n   expected '%s'\n", in, got.c_str(), out);
        CHECK(got == out);
    };
    expect("Move the data to post grace today.", "Move the data to Postgres today.");
    expect("Store sessions in readies@low now.", "Store sessions in Redis now.");
    expect("The light was red is what I said.", "The light was red is what I said.");
    expect("We post updates daily.", "We post updates daily.");
    // punctuation around the heard words survives the replacement
    expect("Use (post grace) for sessions.", "Use (Postgres) for sessions.");
    expect("Use \"post grace\" for sessions.", "Use \"Postgres\" for sessions.");

    // A term with '+' or '#' matches only where the text has the symbols.
    const std::vector<std::string> langs = {"C++", "C#"};
    auto fix2 = [&](const char *s) {
        std::vector<vocaret::Word> w = make_words(s);
        vocaret::correct_vocabulary(w, langs);
        return vocaret::join_words(w);
    };
    CHECK(fix2("Vitamin C is good.") == "Vitamin C is good.");
    CHECK(fix2("Write it in c++, then port it.") == "Write it in C++, then port it.");
    CHECK(fix2("It is a C# project.") == "It is a C# project.");
}

} // namespace

int main() {
    test_table();
    test_events();
    test_correction_cue();
    test_vocabulary();
    test_correction_across_utterances();
    test_noise();
    test_commands();
    test_originals();
    return t::finish("test_cleanup");
}
