// Decode workers: scheduling, the quality/language strategy around the
// backend, the hallucination guard, stabilisation, and publishing partial,
// commit and final results.
#include "engine.h"

#include "cleanup.h"
#include "common.h"
#include "hallucinations.h"
#include "langguess.h"
#include "vocabfix.h"
#include "text.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace vocaret {

namespace {

constexpr size_t kFinalReserve = 3;        // FINAL + ERROR + FINISHED
constexpr size_t kPartialReserve = 1;
constexpr double kMaxPartialDuty = 0.7;    // partials may occupy a worker at most ~70% of the time
// Tail partials: once the live window is this long, a partial decodes only the
// audio after its settled (stable) words plus this much left context, instead
// of the whole window, so each partial costs about the same however long the
// speaker talks. Finals always decode the whole utterance.
constexpr int32_t kTailPartialMinWindowMs = 3000;
constexpr int32_t kTailPartialContextMs = 1500;
// Words in the first part of a tail window lack left context: the decode's
// words are used only from this far into it; stable words cover the rest.
constexpr int32_t kTailPartialWarmupMs = 500;
constexpr uint32_t kLangDetectMinSpeechMs = 1200;
constexpr float kLangSwitchMargin = 0.30f;      // the alternative must beat the prior by this much
constexpr float kLangSwitchMarginShort = 0.45f; // ... with less than 2 s of speech
constexpr float kRunnerUpCloseness = 0.25f;
constexpr float kLowConfidence = 0.55f;    // mean token probability that triggers the fallback
constexpr float kUncertainWord = 0.45f;
// A FINAL opening with a correction cue may rewrite the previous one when it
// started at most this long after it.
constexpr uint64_t kCorrectionWindowMs = 15000;
// Short utterances where the model is this unsure of every word are noise
// (breath, keyboard, a voice in the background), not speech.
constexpr float kNoiseConf = 0.5f;
constexpr size_t kNoiseMaxWords = 3;
constexpr int32_t kStableRightContextMs = 1000; // a word settles only with this much audio after it
constexpr uint32_t kLidSliceMs = 3000;      // language-ID pre-pass slice
constexpr uint64_t kRetryVoicedMs = 1000;   // empty result with this much voiced speech: try the runner-up language
constexpr size_t kCommitReserve = 2;         // a refresh PARTIAL, and an ERROR when the commit failed
constexpr uint32_t kMinFinalSpeechMs = 80;  // below this a final is rejected without decoding
constexpr uint32_t kWeakEvidenceSpeechMs = 400;
constexpr uint64_t kMinVoicedMs = 120;      // energy VAD: voiced frames required to decode
constexpr float kNoSpeechReject = 0.6f;
constexpr float kLogprobReject = -1.0f;

} // namespace

struct JobResult {
    bool aborted = false;
    bool failed = false;
    vocaret_status status = VOCARET_OK;
    std::string error;
    std::vector<Word> hyp; // window words, utterance-relative times
    std::vector<int32_t> seg_t0; // whisper segment start per segment index, utterance-relative ms
    bool repetition = false;
    float mean_p = 0;
    float avg_logprob = 0;
    float max_no_speech = 0;
    bool rejected = false;
    bool lang_decided = false;
    std::string lang;
    float lang_conf = 0;
    std::string runner;
    float runner_p = 0;
    double decode_ms = 0;
    double lid_ms = 0;
    int passes = 0;
    int audio_ctx = 0;
    bool gated = false;        // not decoded (no speech / no voiced speech)
    std::string empty_reason;  // why a decode with speech produced no text
    // Context carry (audio of the previous utterance as left context):
    bool reused = false;       // a speculative decode's result: not decoded (again) here
    int ctx = 0;               // 0 none, 1 used, 2 fell back to no context
    bool ctx_join_known = false;   // the context decode showed how the previous utterance ends
    bool ctx_sentence_end = false; // ... with sentence punctuation (else it runs on into this one)
    std::string ctx_last_punct;    // trailing punctuation of the previous utterance's last word there
};

namespace {

// ------------------------------------------------- tokens -> words -------

struct FlatTok {
    float p;
    int32_t t0, t1;
    int seg;
};

struct Span {
    size_t b, e;
    bool space_before;
};

// Word text without U+FFFD: whisper can emit a broken multi-byte sequence
// (stray bytes) or a literal replacement character; neither may reach event
// text. *damaged tells the caller to flag the word as uncertain.
std::string drop_replacement_chars(const std::string &raw, bool *damaged) {
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        uint32_t cp;
        const size_t len = utf8_decode(raw, i, &cp);
        if (cp == 0xFFFD) *damaged = true; // invalid byte or a literal U+FFFD
        else out.append(raw, i, len);
        i += len;
    }
    return out;
}

// Merges sub-word tokens into words. A word starts after whitespace; every
// CJK code point is its own word; punctuation stays attached. Times come from
// token timestamps when present, else from the segment span by characters.
void words_from_output(const DecodeOutput &out, int32_t offset_ms, std::vector<Word> &words, float *mean_p,
                       float *avg_logprob, float *max_no_speech) {
    words.clear();
    std::string full;
    std::vector<int> byte_tok;
    std::vector<FlatTok> toks;
    double sp = 0, sl = 0;
    float mns = 0;
    for (size_t si = 0; si < out.segments.size(); ++si) {
        const SegmentOut &seg = out.segments[si];
        mns = std::max(mns, seg.no_speech_prob);
        for (const TokenOut &t : seg.tokens) {
            toks.push_back(FlatTok{t.p, t.t0_ms, t.t1_ms, static_cast<int>(si)});
            full += t.text;
            byte_tok.insert(byte_tok.end(), t.text.size(), static_cast<int>(toks.size() - 1));
            sp += t.p;
            sl += t.plog;
        }
    }
    *mean_p = toks.empty() ? 0.0f : float(sp / toks.size());
    *avg_logprob = toks.empty() ? 0.0f : float(sl / toks.size());
    *max_no_speech = mns;

    std::vector<Span> spans;
    bool have = false, space = false;
    Span cur{0, 0, false};
    size_t i = 0;
    while (i < full.size()) {
        uint32_t cp;
        const size_t len = utf8_decode(full, i, &cp);
        const bool invalid = cp == 0xFFFD && len == 1 && static_cast<unsigned char>(full[i]) >= 0x80;
        if (invalid) {
            if (have) cur.e = i + len;
        } else if (is_space_cp(cp)) {
            if (have) spans.push_back(cur);
            have = false;
            space = true;
        } else if (is_cjk(cp)) {
            if (have) spans.push_back(cur);
            spans.push_back(Span{i, i + len, space});
            have = false;
            space = false;
        } else {
            if (!have) {
                cur = Span{i, i + len, space};
                have = true;
                space = false;
            }
            cur.e = i + len;
        }
        i += len;
    }
    if (have) spans.push_back(cur);

    for (const Span &s : spans) {
        Word w;
        bool damaged = false;
        w.text = drop_replacement_chars(full.substr(s.b, s.e - s.b), &damaged);
        if (w.text.empty()) continue;
        if (damaged) w.flags |= VOCARET_WORD_FLAG_UNCERTAIN;
        w.sep = words.empty() ? "" : (s.space_before ? " " : "");
        const int t_first = byte_tok[s.b], t_last = byte_tok[s.e - 1];
        double cp = 0;
        int32_t t0 = -1, t1 = -1;
        for (int t = t_first; t <= t_last; ++t) {
            const FlatTok &ft = toks[static_cast<size_t>(t)];
            cp += ft.p;
            if (ft.t0 >= 0 && (t0 < 0 || ft.t0 < t0)) t0 = ft.t0;
            if (ft.t1 >= 0) t1 = std::max(t1, ft.t1);
        }
        w.conf = float(cp / (t_last - t_first + 1));
        w.seg = toks[static_cast<size_t>(t_first)].seg;
        w.t0_ms = t0;
        w.t1_ms = t1;
        words.push_back(std::move(w));
    }
    // Spread words without token times over their segment by character count.
    size_t a = 0;
    while (a < words.size()) {
        size_t b = a;
        while (b < words.size() && words[b].seg == words[a].seg) ++b;
        const SegmentOut &seg = out.segments[static_cast<size_t>(words[a].seg)];
        size_t total = 0;
        for (size_t k = a; k < b; ++k) total += words[k].text.size() + 1;
        size_t acc = 0;
        for (size_t k = a; k < b; ++k) {
            const double f0 = double(acc) / double(std::max<size_t>(1, total));
            acc += words[k].text.size() + 1;
            const double f1 = double(acc - 1) / double(std::max<size_t>(1, total));
            if (words[k].t0_ms < 0) words[k].t0_ms = int32_t(seg.t0_ms + f0 * (seg.t1_ms - seg.t0_ms));
            if (words[k].t1_ms < 0) words[k].t1_ms = int32_t(seg.t0_ms + f1 * (seg.t1_ms - seg.t0_ms));
        }
        a = b;
    }
    for (auto &w : words) {
        w.t0_ms += static_cast<int32_t>(offset_ms);
        w.t1_ms += static_cast<int32_t>(offset_ms);
        if (w.t1_ms < w.t0_ms) w.t1_ms = w.t0_ms;
    }
    fill_norms(words);
}

// ------------------------------------------------------------ language ---

float prob_of(const std::vector<std::pair<std::string, float>> &probs, const std::string &code) {
    for (const auto &p : probs)
        if (p.first == code) return p.second;
    return 0.0f;
}

// Hysteresis: keep the prior unless the alternative wins by a clear margin.
void decide_language(const std::vector<std::pair<std::string, float>> &probs, const std::string &prior,
                     uint64_t speech_ms, JobResult &r) {
    if (probs.empty()) return;
    std::vector<std::pair<std::string, float>> sorted = probs;
    std::sort(sorted.begin(), sorted.end(), [](const auto &x, const auto &y) { return x.second > y.second; });
    const float p_prior = prob_of(probs, prior);
    const float margin = speech_ms < 2000 ? kLangSwitchMarginShort : kLangSwitchMargin;
    std::string chosen = sorted[0].first;
    if (chosen != prior && p_prior > 0.0f && sorted[0].second - p_prior < margin) chosen = prior;
    r.lang_decided = true;
    r.lang = chosen;
    r.lang_conf = prob_of(probs, chosen);
    for (const auto &p : sorted) {
        if (p.first != chosen) {
            r.runner = p.first;
            r.runner_p = p.second;
            break;
        }
    }
}

// --------------------------------------------------------------- guard ---

// line_table: the known-hallucination-line check, for backends that write
// such lines on non-speech (whisper); a transducer does not, and its "Thank
// you." is what the user said.
void apply_guard(JobResult &r, bool suppress, uint64_t speech_ms, bool line_table) {
    r.repetition = cut_repetition_loops(r.hyp) || r.repetition;
    if (!suppress || r.hyp.empty()) return;
    if (r.max_no_speech > kNoSpeechReject && r.avg_logprob < kLogprobReject) {
        r.rejected = true;
        r.empty_reason = "guard: no-speech probability high and log-probability low";
        return;
    }
    const HallucinationTier tier = line_table ? classify_hallucination(join_words(r.hyp)) : HallucinationTier::None;
    if (tier == HallucinationTier::Strong) {
        r.rejected = true;
        r.empty_reason = "guard: known hallucination line";
    } else if (tier == HallucinationTier::Weak) {
        const bool weak_evidence = speech_ms < kWeakEvidenceSpeechMs || r.mean_p < 0.6f || r.max_no_speech > 0.3f;
        if (weak_evidence) {
            r.rejected = true;
            r.empty_reason = "guard: hallucination-like line with weak acoustic evidence";
        }
    }
}

} // namespace

// ----------------------------------------------------------- scheduling ---

namespace {

bool has_queued_partial(const Session &s) {
    for (const auto &e : s.events)
        if (e->kind == VOCARET_EVENT_PARTIAL) return true;
    return false;
}

// Text before the live window: committed phrases, then phrases awaiting their
// commit decode (provisional text). The decoder prompt for partials.
std::string join_display_prefix(const UttText &tr) {
    std::vector<Word> all = tr.committed;
    for (const auto &p : tr.pending) all.insert(all.end(), p.words.begin(), p.words.end());
    return join_words(all);
}

size_t transcript_stable_end(const Session &s); // below, with the publish code

// An event allocated before the decode, to queue if building the real one
// fails. A spare FINAL stands for an utterance without text: nothing joins
// (VOCARET_JOIN_NONE) and the running transcript is what it was, so a host
// that displays `transcript` keeps the take's text.
EventPtr spare(int kind, uint32_t utt, const char *message, int status, const Session *s = nullptr) {
    EventSpec e;
    e.kind = kind;
    e.utterance_id = utt;
    e.status = status;
    if (message) e.message = message;
    if (kind == VOCARET_EVENT_FINAL) {
        e.join = VOCARET_JOIN_NONE;
        if (s) {
            e.transcript = s->transcript;
            e.transcript_stable = static_cast<uint32_t>(transcript_stable_end(*s));
        }
    }
    return EventPtr(make_event(e, 0, 0));
}

} // namespace

std::shared_ptr<Job> Engine::pick_job_locked(double now, double *wait_ms,
                                             std::vector<std::shared_ptr<Session>> &retired) {
    *wait_ms = -1;
    if (take_fault(kFaultBuildJob)) throw std::bad_alloc(); // tests: nothing taken yet
    std::shared_ptr<Session> seg_s, part_s, spec_s;
    for (auto it = runq_.begin(); it != runq_.end();) {
        // `keep` must outlive the lock guard: erasing the list entry below can
        // drop the last reference to a closed session.
        const std::shared_ptr<Session> keep = *it;
        Session &s = *keep;
        std::lock_guard<std::mutex> lk(s.m);
        if (s.closed.load() || s.engine_gone) {
            // This may be the last reference to a closed session. The caller
            // releases it after dropping the scheduler lock: destroying a
            // session frees its buffers and VAD state and can free the
            // model, which must not hold up every other session (or run the
            // host's log callback under a library lock).
            retired.push_back(keep);
            s.in_runq = false;
            it = runq_.erase(it);
            continue;
        }
        const size_t room = s.event_room();
        const bool seg_pending = !s.segq.empty() && s.segq.front()->ready && !s.seg_inflight;
        const bool part_pending = s.live && s.live->partial_wanted && !s.part_inflight;
        const bool spec_pending = s.spec_seg && !s.spec_inflight;
        if (spec_pending && !spec_s) spec_s = keep;
        if (!seg_pending && !part_pending && !spec_pending) {
            s.in_runq = false; // re-added by kick_scheduler when new work or a free slot appears
            it = runq_.erase(it);
            continue;
        }
        if (seg_pending) {
            const size_t need = s.segq.front()->final ? kFinalReserve : kCommitReserve;
            if (room >= need) {
                if (!seg_s) seg_s = keep;
            } else {
                s.waiting_room = true;
            }
        }
        if (part_pending) {
            if (room >= kPartialReserve || has_queued_partial(s)) {
                const double interval =
                    std::max<double>(s.cfg.partial_interval_ms, s.partial_ema_ms / kMaxPartialDuty);
                const double eligible = s.last_partial_start_ms + interval;
                if (now >= eligible) {
                    if (!part_s) part_s = keep;
                } else {
                    const double w = eligible - now;
                    if (*wait_ms < 0 || w < *wait_ms) *wait_ms = w;
                }
            } else {
                s.waiting_room = true;
            }
        }
        ++it;
    }
    // Segments first, then speculative finals (they shorten the wait for a
    // FINAL), then partials.
    const bool is_seg = seg_s != nullptr;
    const bool is_spec = !is_seg && spec_s != nullptr;
    std::shared_ptr<Session> sp = is_seg ? seg_s : (is_spec ? spec_s : part_s);
    if (!sp) return nullptr;
    Session &s = *sp;
    auto job = std::make_shared<Job>();
    {
        std::lock_guard<std::mutex> lk(s.m);
        // The session lock was released after the scan: reset/cancel/close or
        // the ingest thread may have changed what is pending, and the ingest
        // thread may have queued events into the room the scan saw (without
        // this check the reservation below could exceed max_queued_events).
        // Re-validate; the rescan marks the session as waiting for room.
        const bool still_ok =
            !s.closed.load() && !s.engine_gone &&
            (is_seg ? (!s.segq.empty() && s.segq.front()->ready && !s.seg_inflight &&
                       s.event_room() >= (s.segq.front()->final ? kFinalReserve : kCommitReserve))
                    : is_spec ? (s.spec_seg && !s.spec_inflight)
                              : (s.live && s.live->partial_wanted && !s.part_inflight &&
                                 (s.event_room() >= kPartialReserve || has_queued_partial(s))));
        if (!still_ok) {
            *wait_ms = 0; // rescan right away
            return nullptr;
        }
        job->session = sp;
        job->epoch = s.epoch;
        job->context = s.context;
        job->started_ms = now;
        if (is_seg) {
            // Preallocate first: if this throws, the segment is still queued.
            EventPtr err = spare(VOCARET_EVENT_ERROR, s.segq.front()->tr->id,
                                 "internal error while publishing a decode result", VOCARET_ERR_INTERNAL);
            EventPtr fin, done;
            if (s.segq.front()->final) {
                // Finals of one session are decoded one at a time, so the
                // transcript cannot change before this job publishes.
                fin = spare(VOCARET_EVENT_FINAL, s.segq.front()->tr->id, nullptr, VOCARET_OK, &s);
                done = spare(VOCARET_EVENT_FINISHED, s.segq.front()->tr->id, nullptr, VOCARET_OK);
            }
            std::string prompt = join_words(s.segq.front()->tr->committed);
            job->spare_error = std::move(err);
            job->spare_final = std::move(fin);
            job->spare_finished = std::move(done);
            job->prompt_text = std::move(prompt);
            job->seg = std::move(s.segq.front());
            s.segq.pop_front();
            SegmentReq &g = *job->seg;
            job->kind = g.final ? JobKind::Final : JobKind::Commit;
            job->model = s.backend;
            job->tr = g.tr;
            job->window_offset_ms = static_cast<int32_t>((static_cast<int64_t>(g.start_sample) -
                                                          static_cast<int64_t>(g.tr->start_sample)) /
                                                         static_cast<int64_t>(kSamplesPerMs));
            job->speech_ms = g.speech_samples / kSamplesPerMs;
            job->voiced_ms = g.voiced_samples / kSamplesPerMs;
            job->voicing_known = g.voicing_known;
            job->reserved = g.final ? kFinalReserve : kCommitReserve;
            s.seg_inflight = job;
        } else if (is_spec) {
            // Speculative final: the FINAL segment as seal_utterance will build
            // it; no events, so no event room or spare events.
            job->seg = std::move(s.spec_seg);
            SegmentReq &g = *job->seg;
            job->kind = JobKind::Final;
            job->speculative = true;
            job->spec_id = s.spec_id;
            job->prompt_text = join_words(g.tr->committed);
            job->model = s.backend;
            job->tr = g.tr;
            job->window_offset_ms = static_cast<int32_t>((static_cast<int64_t>(g.start_sample) -
                                                          static_cast<int64_t>(g.tr->start_sample)) /
                                                         static_cast<int64_t>(kSamplesPerMs));
            job->speech_ms = g.speech_samples / kSamplesPerMs;
            job->voiced_ms = g.voiced_samples / kSamplesPerMs;
            job->voicing_known = g.voicing_known;
            job->reserved = 0;
            s.spec_inflight = job;
            s.spec_context = s.context;
        } else {
            LiveWindow &w = *s.live;
            const int32_t win_off_ms = static_cast<int32_t>((w.start_sample - w.tr->start_sample) / kSamplesPerMs);
            size_t from = 0; // samples into the window
            if (!w.stab.stable.empty() && w.stab.stable.back().t1_ms >= 0 &&
                static_cast<int64_t>(w.audio.size()) >= int64_t(kTailPartialMinWindowMs) * kSamplesPerMs) {
                const int64_t settled_end = int64_t(w.stab.stable.back().t1_ms) - win_off_ms; // window-relative ms
                const int64_t cut_ms = settled_end - kTailPartialContextMs;
                if (cut_ms > 0) from = static_cast<size_t>(cut_ms) * kSamplesPerMs;
                // A word's end time can lie past the audio it was decoded
                // from (padded encoder context): never cut beyond the window,
                // and keep at least the tail context to decode.
                const size_t keep = static_cast<size_t>(kTailPartialContextMs) * kSamplesPerMs;
                from = std::min(from, w.audio.size() - std::min(w.audio.size(), keep));
            }
            job->window.assign(w.audio.begin() + static_cast<std::ptrdiff_t>(from), w.audio.end());
            if (from) job->tail_keep_ms = win_off_ms + static_cast<int32_t>(from / kSamplesPerMs) + kTailPartialWarmupMs;
            job->prompt_text = join_display_prefix(*w.tr);
            w.partial_wanted = false;
            w.audio_at_request = w.audio.size();
            job->kind = JobKind::Partial;
            job->model = s.partial_backend;
            job->tr = w.tr;
            job->wid = w.wid;
            job->window_offset_ms = win_off_ms + static_cast<int32_t>(from / kSamplesPerMs);
            job->speech_ms = w.speech_samples / kSamplesPerMs;
            job->voiced_ms = w.voiced_samples / kSamplesPerMs;
            job->voicing_known = w.voicing_known;
            job->reserved = kPartialReserve;
            s.last_partial_start_ms = now;
            s.part_inflight = job;
        }
        UttText &tr = *job->tr;
        job->utt_id = tr.id;
        job->utt_speech_ms = tr.speech_samples / kSamplesPerMs;
        job->lang_decided = tr.lang_decided;
        job->lang = tr.lang_decided ? tr.lang : s.last_lang;
        job->lang_conf = tr.lang_conf;
        job->runner_lang = tr.runner_lang;
        job->runner_p = tr.runner_p;
        if (is_spec) {
            s.spec_lang_decided = job->lang_decided;
            s.spec_lang = job->lang;
        }
        s.reserved += job->reserved;
    }
    // Round-robin: the picked session goes to the back of the queue.
    for (auto it = runq_.begin(); it != runq_.end(); ++it) {
        if (it->get() == &s) {
            runq_.splice(runq_.end(), runq_, it);
            break;
        }
    }
    return job;
}

void Engine::worker_loop(int index) {
    ScopedLogSink sink(&log_);
    while (true) {
        std::shared_ptr<Job> job;
        std::vector<std::shared_ptr<Session>> retired; // destroyed without the scheduler lock
        try {
            std::unique_lock<std::mutex> lk(sched_m_);
            while (true) {
                if (shutdown_.load()) return;
                double wait_ms = -1;
                job = pick_job_locked(now_ms(), &wait_ms, retired);
                if (!retired.empty()) {
                    // Listed as running before the lock is released, so that a
                    // destroy() in this window aborts the job with the others.
                    if (job) running_[static_cast<size_t>(index)] = job;
                    lk.unlock();
                    retired.clear();
                    lk.lock();
                    if (!job) continue; // the queue may have changed meanwhile
                }
                if (job) break;
                ++idle_workers_;
                if (wait_ms >= 0)
                    sched_cv_.wait_for(lk, std::chrono::microseconds(static_cast<int64_t>(wait_ms * 1000) + 100));
                else
                    sched_cv_.wait(lk);
                --idle_workers_;
            }
            running_[static_cast<size_t>(index)] = job;
        } catch (...) {
            // Allocation failure while building a job; whatever was not taken
            // stays queued. Back off and retry.
            VOCARET_LOGF(&log_, VOCARET_LOG_ERROR, "vocaret: worker could not build a decode job (out of memory?)");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        JobResult res;
        try {
            // A segment left the queue: the ingest thread may continue.
            if (job->kind != JobKind::Partial) kick_ingest(job->session);
            run_job(*job, res);
        } catch (const Error &e) {
            res.failed = true;
            res.status = e.status();
            res.error = e.what();
        } catch (const std::bad_alloc &) {
            res.failed = true;
            res.status = VOCARET_ERR_OUT_OF_MEMORY;
        } catch (...) {
            res.failed = true;
            res.status = VOCARET_ERR_INTERNAL;
        }
        {
            std::lock_guard<std::mutex> lk(sched_m_);
            running_[static_cast<size_t>(index)] = nullptr;
        }
        if (!res.reused) decodes_total_++;
        if (!res.reused) decode_ms_total_ += static_cast<uint64_t>(res.decode_ms + res.lid_ms);
        try {
            publish(*job, res);
        } catch (...) {
            publish_failed(*job);
        }
        auto s = job->session;
        job.reset(); // frees the audio before waiting again
        try {
            kick_scheduler(s);
        } catch (...) {
        }
    }
}

// A publish threw (allocation): terminate the job's bookkeeping with the
// preallocated events so the host still gets ERROR / FINAL / FINISHED.
// A speculative final finished (r == nullptr: it failed). Its result is kept
// for the FINAL if it is still the current speculation; a FINAL segment that
// was waiting for it becomes ready either way (with the result, or to be
// decoded as usual).
void finish_spec_locked(Session &s, Job &job, const JobResult *r) noexcept {
    if (s.spec_inflight.get() == &job) s.spec_inflight.reset();
    const bool current = job.epoch == s.epoch && !s.closed.load() && !s.engine_gone && !s.cancelled &&
                         job.spec_id == s.spec_id && s.spec_utt == job.utt_id;
    if (!current) return;
    std::shared_ptr<JobResult> res;
    if (r && !r->aborted && !r->failed) {
        try {
            res = std::make_shared<JobResult>(*r);
        } catch (...) {
        }
        // For the endpoint: does this decode end a sentence?
        if (!r->hyp.empty()) {
            const std::string &last = r->hyp.back().text;
            const char c = last.empty() ? ' ' : last.back();
            s.spec_open = (c == '.' || c == '?' || c == '!') ? 0 : 1;
        }
    }
    if (s.spec_waiting) {
        SegmentReq &g = *s.spec_waiting;
        if (res) {
            g.spec_result = std::move(res);
            g.spec_context = s.spec_context;
            g.spec_lang_decided = s.spec_lang_decided;
            g.spec_lang = s.spec_lang;
        }
        g.ready = true;
        s.spec_waiting = nullptr;
        s.spec_utt = 0;
        s.spec_context.reset();
    } else if (res) {
        s.spec_result = std::move(res);
    } else {
        s.spec_utt = 0;
        s.spec_context.reset();
    }
}

void Engine::publish_failed(Job &job) noexcept {
    Session &s = *job.session;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(s.m);
        if (job.speculative) {
            finish_spec_locked(s, job, nullptr);
            return;
        }
        if (job.kind == JobKind::Partial) {
            if (s.part_inflight.get() == &job) s.part_inflight.reset();
        } else if (s.seg_inflight.get() == &job) {
            s.seg_inflight.reset();
        }
        // Engine destroy aborts running decodes: their results are not
        // reported (the host sees VOCARET_ERR_SHUTDOWN from poll instead).
        const bool current = job.epoch == s.epoch && !s.closed.load() && !s.engine_gone && !s.cancelled &&
                             !shutdown_.load();
        if (!current) return;
        if (!job.reserve_released) {
            s.reserved -= std::min(s.reserved, job.reserved);
            job.reserve_released = true;
        }
        // Queuing a preallocated event can still need memory (the deque);
        // bookkeeping below happens regardless.
        auto put = [&](EventPtr &ev) {
            if (!ev) return;
            try {
                notify = s.enqueue_ready(std::move(ev)) || notify;
            } catch (...) {
            }
        };
        put(job.spare_error);
        if (job.kind == JobKind::Commit && !job.text_applied && job.seg) {
            // Keep the phrase's provisional text so the FINAL still has it.
            try {
                SegmentReq &g = *job.seg;
                UttText &tr = *job.tr;
                std::vector<Word> words;
                for (const auto &pe : tr.pending)
                    if (pe.seq >= g.first_seq && pe.seq <= g.last_seq)
                        words.insert(words.end(), pe.words.begin(), pe.words.end());
                tr.committed.insert(tr.committed.end(), words.begin(), words.end());
                while (!tr.pending.empty() && tr.pending.front().seq >= g.first_seq &&
                       tr.pending.front().seq <= g.last_seq)
                    tr.pending.pop_front();
            } catch (...) {
            }
            job.text_applied = true;
        }
        if (job.kind == JobKind::Final) {
            if (!job.text_applied) {
                put(job.spare_final);
                if (s.outstanding_finals > 0) {
                    s.outstanding_finals--;
                    s.finals_done++;
                }
                job.text_applied = true;
            }
            // (With a flush pending, the ingest thread queues FLUSHED, then FINISHED.)
            if (s.finishing && s.ingest_drained && s.outstanding_finals == 0 && s.flush_waits.empty() &&
                s.state != VOCARET_STATE_FINISHED) {
                put(job.spare_finished);
                s.state = VOCARET_STATE_FINISHED;
            }
        }
        s.update_state_locked();
    }
    VOCARET_LOGF(&log_, VOCARET_LOG_ERROR, "vocaret: publishing a decode result failed; reported as ERROR");
    if (notify) s.fire_notify();
    if (job.kind != JobKind::Partial) {
        try {
            kick_ingest(job.session); // it may be waiting to queue the next segment
        } catch (...) {
        }
    }
}

// ------------------------------------------------------------- strategy ---

namespace {

// Log-linear pooling of two language posteriors (same candidates), each
// weighted by the audio it saw: p ~ a^wa * b^wb with wa + wb = 1. The decode's
// own estimate covers the whole window, the pre-pass only its first seconds,
// so a confident pre-pass on a short slice cannot outvote the window.
std::vector<std::pair<std::string, float>> combine(const std::vector<std::pair<std::string, float>> &a, double a_ms,
                                                    const std::vector<std::pair<std::string, float>> &b, double b_ms) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const double wa = a_ms / std::max(1.0, a_ms + b_ms), wb = 1.0 - wa;
    std::vector<std::pair<std::string, float>> out;
    double sum = 0;
    for (const auto &x : a) {
        const double v = std::exp(wa * std::log(std::max(1e-6f, x.second)) +
                                  wb * std::log(std::max(1e-6f, prob_of(b, x.first))));
        out.emplace_back(x.first, float(v));
        sum += v;
    }
    for (auto &x : out) x.second = float(x.second / sum);
    return out;
}

// Keeps the words of a segment decode that belong to its phrase (the rest is
// right seam context and belongs to the next phrase): words that start
// before the cut (the next phrase's audio starts there, so an earlier word
// can only come from this decode; the last word before a pause often
// stretches into it) and are not in a whisper segment that starts within
// 700 ms after the cut (segment times are predicted timestamp tokens, more
// reliable than token-level word times, which put words after the pause
// before the cut). The left side (context before core_from, if any) is cut
// by midpoint.
constexpr int32_t kSegmentSplitWindowMs = 700;
void keep_core(const Job &job, std::vector<Word> &hyp, const std::vector<int32_t> &seg_t0) {
    if (job.kind == JobKind::Partial || !job.seg) return;
    const SegmentReq &g = *job.seg;
    const uint64_t base = job.tr->start_sample;
    const int64_t from = static_cast<int64_t>((g.core_from - base) / kSamplesPerMs);
    const int64_t to =
        g.core_to == UINT64_MAX ? INT64_MAX : static_cast<int64_t>((g.core_to - base) / kSamplesPerMs);
    // The first segment starting in [cut, cut + 700 ms): everything from it
    // on is the next phrase even where its word times say otherwise.
    int split_seg = -1;
    if (to != INT64_MAX) {
        for (size_t si = 1; si < seg_t0.size(); ++si) {
            const int64_t st = seg_t0[si];
            if (st >= to && st < to + kSegmentSplitWindowMs) {
                split_seg = static_cast<int>(si);
                break;
            }
        }
    }
    hyp.erase(std::remove_if(hyp.begin(), hyp.end(),
                             [&](const Word &w) {
                                 const int64_t mid = (int64_t(w.t0_ms) + int64_t(w.t1_ms)) / 2;
                                 if (mid < from || int64_t(w.t0_ms) >= to) return true;
                                 return split_seg >= 0 && w.seg >= split_seg;
                             }),
              hyp.end());
    if (!hyp.empty()) hyp.front().sep.clear();
}

// A phrase decode whose words could not have been spoken in it: whisper
// continuing its prompt over a near-silent tail ("... as a member of the
// Senate. The first time she was in the first place, ..."). Bound: 2 + 6
// words per second of the larger of the VAD's speech and half the phrase.
// Only for backends that take a prompt (the failure needs one): on Parakeet
// it rejected real fast speech (fleurs-en-01936 at 1.5x: 44 words, 5.9 s
// voiced) and nothing else.
constexpr double kMaxWordsPerSecond = 6.0;
bool too_many_words(const Job &job, const std::vector<Word> &hyp) {
    if (!job.seg) return false;
    const SegmentReq &g = *job.seg;
    const uint64_t end = std::min<uint64_t>(g.core_to, g.start_sample + g.audio.size());
    const double core_s = double(end - g.core_from) / kSampleRate;
    const double speech_s = double(job.speech_ms) / 1000.0;
    const double cap = 2.0 + kMaxWordsPerSecond * std::max(speech_s, 0.5 * core_s);
    return double(hyp.size()) > cap;
}

// Context carry guard (see run_job): with at least this much speech, fewer
// words per second of it than this means the context decode lost the part.
constexpr double kCtxCheckMinSpeechS = 1.5;
constexpr double kCtxMinWordsPerSpeechS = 0.5;

// VOCARET_VOCAB_FIX=0 turns the post-hoc correction off (measurements).
bool vocab_fix_enabled() {
    static const bool on = [] {
        const char *e = std::getenv("VOCARET_VOCAB_FIX");
        return !(e && e[0] == '0');
    }();
    return on;
}

int lid_ctx_for(size_t n_samples) {
    // Slice length plus a small margin, rounded up to 16 positions.
    const int ctx = static_cast<int>((n_samples + 319) / 320) + 10;
    return (ctx + 15) / 16 * 16;
}

// The encoder context a decode of n samples uses (mirrors the backend's
// elastic rule: window + 64 positions, rounded up to 32, at least 256).
int decode_ctx_for(size_t n_samples) {
    int ctx = static_cast<int>((n_samples + 319) / 320) + 64;
    ctx = (ctx + 31) / 32 * 32;
    return std::min(1500, std::max(256, ctx));
}

} // namespace

void Engine::run_job(Job &job, JobResult &r) {
    // A speculative decode of this exact segment finished before the
    // endpoint was confirmed: it is the result if every other input is the
    // same (vocabulary snapshot, language state); else decode as usual.
    if (job.seg && job.seg->spec_result && job.seg->spec_context == job.context &&
        job.seg->spec_lang_decided == job.lang_decided && job.seg->spec_lang == job.lang) {
        r = *job.seg->spec_result;
        r.reused = true; // (its decode time was counted in the stats when it ran)
        return;
    }
    Session &s = *job.session;
    const SessionConfig &cfg = s.cfg;
    BackendModel &model = *job.model;
    const bool is_seg = job.kind != JobKind::Partial;
    const std::vector<float> &audio = is_seg ? job.seg->audio : job.window;
    const float *samples = audio.data();
    const size_t n = audio.size();

    r.lang = job.lang;
    r.lang_decided = job.lang_decided;
    r.lang_conf = job.lang_conf;
    r.runner = job.runner_lang;
    r.runner_p = job.runner_p;
    if (is_seg && cfg.suppress_hallucinations && job.speech_ms < kMinFinalSpeechMs) {
        r.rejected = true; // nothing the VAD called speech: never decoded
        r.gated = true;
        return;
    }
    if (cfg.suppress_hallucinations && job.voicing_known && job.voiced_ms < kMinVoicedMs) {
        // Energy above the floor but no harmonic (voiced) frames: noise, not
        // speech. Whisper hallucinates fluent sentences on noise, so such a
        // window is never decoded.
        r.rejected = is_seg;
        r.gated = true;
        VOCARET_LOGF(&log_, VOCARET_LOG_DEBUG, "vocaret: utt %u: %llu ms of speech-energy but %llu ms voiced: not decoded",
               job.utt_id, static_cast<unsigned long long>(job.speech_ms),
               static_cast<unsigned long long>(job.voiced_ms));
        return;
    }
    if (n < size_t(kSamplesPerMs) * 100) { // whisper ignores < 100 ms
        r.gated = true;
        return;
    }

    const BackendCaps caps = model.caps();
    // Language choice applies only to backends that can be told the language
    // (and identified from audio); others transcribe whatever is spoken.
    const bool multi = model.multilingual() && cfg.languages.size() > 1 && caps.language_select;
    const bool decide_now =
        multi && caps.language_detect && !job.lang_decided && (is_seg || job.utt_speech_ms >= kLangDetectMinSpeechMs);
    const bool accurate_final = is_seg && cfg.quality == VOCARET_QUALITY_ACCURATE;

    // 1. Language pre-pass: encoder only, on the first seconds, with the
    //    cheapest model at hand, so a wrong prior costs a fraction of a decode.
    //    Skipped when it would cost about as much as the decode itself (same
    //    model, window encoder context < 2x the pre-pass context): then the
    //    decode runs in the prior and its own language estimate decides,
    //    re-decoding only if the prior was wrong.
    std::vector<std::pair<std::string, float>> lid1;
    double lid1_ms = 0;
    if (decide_now) {
        BackendModel &lid_model =
            (s.partial_backend->multilingual() && s.partial_backend->caps().language_detect) ? *s.partial_backend : model;
        DetectParams dp;
        dp.samples = samples;
        dp.n_samples = std::min(n, size_t(kLidSliceMs) * kSamplesPerMs);
        dp.candidates = cfg.languages;
        dp.audio_ctx = std::max(lid_ctx_for(dp.n_samples), lid_model.lid_min_audio_ctx());
        dp.n_threads = static_cast<int>(is_seg ? compute_threads() : partial_threads());
        dp.abort = &job.abort;
        const bool cheap = &lid_model != &model || decode_ctx_for(n) >= 2 * dp.audio_ctx;
        if (cheap) {
            DetectOutput dout;
            lid_model.detect_language(dp, dout);
            r.lid_ms += dout.ms;
            if (dout.aborted) {
                r.aborted = true;
                return;
            }
            if (!dout.failed) {
                lid1 = dout.probs;
                lid1_ms = double(dp.n_samples) / kSamplesPerMs;
                decide_language(lid1, job.lang, job.utt_speech_ms, r);
            }
        }
    }

    DecodeParams p;
    p.samples = samples;
    p.n_samples = n;
    p.window_offset_ms = job.window_offset_ms;
    p.utterance_id = job.utt_id;
    p.language = model.multilingual() ? r.lang : "";
    p.context = job.context;
    p.committed_text = job.prompt_text;
    p.beam = accurate_final;
    p.beam_size = 5;
    p.temperature_fallback = accurate_final;
    // Token timestamps are post-processing in whisper.cpp (a pass over the
    // signal energy); they give stabilisation, phrase splits and word details
    // real word times, so they are always on.
    p.token_timestamps = true;
    p.elastic_audio_ctx = true;
    p.final_pass = is_seg; // partials stay greedy (their cadence), text that is kept gets the search
    p.n_threads = static_cast<int>(is_seg ? compute_threads() : partial_threads());
    p.abort = &job.abort;
    // 2. Free second opinion: one decoder step on the decode's own encoder output.
    if (decide_now) p.detect_candidates = cfg.languages;

    auto run = [&](const DecodeParams &dp, DecodeOutput &out) {
        model.decode(dp, out);
        r.decode_ms += out.decode_ms;
        r.passes++;
        r.audio_ctx = out.audio_ctx;
        if (out.aborted) r.aborted = true;
        if (out.failed) {
            r.failed = true;
            r.status = VOCARET_ERR_BACKEND;
            r.error = out.error;
        }
        return !out.aborted && !out.failed;
    };
    size_t cut_words[3] = {0, 0, 0}; // dropped by the loop / echo / crammed-tail cutters (debug log)
    auto adopt = [&](const DecodeOutput &o, JobResult &dst) {
        words_from_output(o, job.window_offset_ms, dst.hyp, &dst.mean_p, &dst.avg_logprob, &dst.max_no_speech);
        dst.seg_t0.clear();
        for (const auto &sg : o.segments) dst.seg_t0.push_back(sg.t0_ms + static_cast<int32_t>(job.window_offset_ms));
        const size_t n0 = dst.hyp.size();
        dst.repetition = cut_repetition_loops(dst.hyp);
        const size_t n1 = dst.hyp.size();
        cut_echo_tail(dst.hyp);    // a re-read of the window start in its tail: just dropped (no beam retry)
        const size_t n2 = dst.hyp.size();
        cut_crammed_tail(dst.hyp); // invented low-confidence words squeezed after the speech
        cut_words[0] += n0 - n1;
        cut_words[1] += n1 - n2;
        cut_words[2] += n2 - dst.hyp.size();
    };

    DecodeOutput out;
    if (!run(p, out)) return;
    if (decide_now && !out.lang_probs.empty()) {
        const std::string first = r.lang;
        JobResult d2;
        decide_language(combine(lid1, lid1_ms, out.lang_probs, double(n) / kSamplesPerMs), job.lang,
                        job.utt_speech_ms, d2);
        r.lang_decided = true;
        r.lang_conf = d2.lang_conf;
        r.runner = d2.runner;
        r.runner_p = d2.runner_p;
        if (d2.lang != first) {
            // The two estimates together overrule the pre-pass: re-decode once.
            r.lang = d2.lang;
            DecodeParams p2 = p;
            p2.language = r.lang;
            p2.detect_candidates.clear();
            DecodeOutput out2;
            if (!run(p2, out2)) return;
            out = std::move(out2);
        }
    }
    adopt(out, r);

    if (is_seg && cfg.quality != VOCARET_QUALITY_FAST && caps.beam) {
        // BALANCED: one beam-search re-decode when greedy looks unreliable.
        if (cfg.quality == VOCARET_QUALITY_BALANCED &&
            (r.mean_p < kLowConfidence || r.repetition || r.avg_logprob < kLogprobReject)) {
            DecodeParams pb = p;
            pb.language = model.multilingual() ? r.lang : "";
            pb.detect_candidates.clear();
            pb.beam = true;
            DecodeOutput ob;
            if (!run(pb, ob)) return;
            JobResult alt;
            adopt(ob, alt);
            if (r.repetition || (!alt.hyp.empty() && alt.avg_logprob > r.avg_logprob)) {
                r.hyp = std::move(alt.hyp);
                r.seg_t0 = std::move(alt.seg_t0);
                r.mean_p = alt.mean_p;
                r.avg_logprob = alt.avg_logprob;
                r.max_no_speech = alt.max_no_speech;
                r.repetition = alt.repetition;
            }
        }
        // Close language call and a weak result: try the runner-up too.
        if (multi && !r.runner.empty() && !r.hyp.empty() && r.mean_p < kLowConfidence &&
            r.lang_conf - r.runner_p < kRunnerUpCloseness) {
            DecodeParams pr = p;
            pr.language = r.runner;
            pr.detect_candidates.clear();
            DecodeOutput orr;
            if (!run(pr, orr)) return;
            JobResult alt;
            adopt(orr, alt);
            if (!alt.hyp.empty() && alt.avg_logprob > r.avg_logprob) {
                std::swap(r.lang, r.runner);
                std::swap(r.lang_conf, r.runner_p);
                r.hyp = std::move(alt.hyp);
                r.seg_t0 = std::move(alt.seg_t0);
                r.mean_p = alt.mean_p;
                r.avg_logprob = alt.avg_logprob;
                r.max_no_speech = alt.max_no_speech;
                r.repetition = alt.repetition;
            }
        }
    }
    // Context carry: the window starts with audio of the previous utterance.
    // The words before the boundary show how that utterance really ends
    // (sentence punctuation or not); they are dropped from this result.
    const bool with_ctx = is_seg && caps.audio_context && job.window_offset_ms < 0;
    if (with_ctx) {
        r.ctx = 1;
        const Word *last_ctx = nullptr;
        for (const auto &w : r.hyp)
            if ((int64_t(w.t0_ms) + int64_t(w.t1_ms)) / 2 < 0) last_ctx = &w;
        if (last_ctx) {
            const std::string &t = last_ctx->text;
            size_t e = t.size();
            while (e > 0 && std::strchr(".,!?;:", t[e - 1])) --e;
            r.ctx_join_known = true;
            r.ctx_last_punct = t.substr(e);
            r.ctx_sentence_end = r.ctx_last_punct.find_first_of(".!?") != std::string::npos;
        }
    }
    keep_core(job, r.hyp, r.seg_t0);
    if (with_ctx) {
        // Guard: a decode that spans two languages can drop one of them. If the
        // current part came out empty or implausibly short for its speech,
        // decode it again without the context.
        const double speech_s = double(job.speech_ms) / 1000.0;
        const bool implausible = r.hyp.empty() || (speech_s >= kCtxCheckMinSpeechS &&
                                                   double(r.hyp.size()) < kCtxMinWordsPerSpeechS * speech_s);
        if (implausible) {
            const size_t off = static_cast<size_t>(job.seg->core_from - job.seg->start_sample);
            DecodeParams pc = p;
            pc.samples = samples + off;
            pc.n_samples = n - std::min(off, n);
            pc.window_offset_ms = job.window_offset_ms + static_cast<int32_t>(off / kSamplesPerMs);
            pc.detect_candidates.clear();
            DecodeOutput oc;
            if (!run(pc, oc)) return;
            JobResult alt;
            const int32_t saved = job.window_offset_ms;
            job.window_offset_ms = pc.window_offset_ms; // adopt() maps times with the job's offset
            adopt(oc, alt);
            job.window_offset_ms = saved;
            keep_core(job, alt.hyp, alt.seg_t0);
            VOCARET_LOGF(&log_, VOCARET_LOG_INFO,
                   "vocaret: utt %u: context decode kept %zu words for %.1f s of speech; without context: %zu",
                   job.utt_id, r.hyp.size(), speech_s, alt.hyp.size());
            r.hyp = std::move(alt.hyp);
            r.seg_t0 = std::move(alt.seg_t0);
            r.mean_p = alt.mean_p;
            r.avg_logprob = alt.avg_logprob;
            r.max_no_speech = alt.max_no_speech;
            r.repetition = alt.repetition;
            r.ctx = 2;
            r.ctx_join_known = false;
        }
    }
    // Backends without a prompt get the vocabulary also as a post-hoc,
    // confidence-gated spelling correction (on top of decoder biasing).
    if (!caps.prompt && job.context && !job.context->vocab.empty() && vocab_fix_enabled())
        correct_vocabulary(r.hyp, job.context->vocab);
    apply_guard(r, cfg.suppress_hallucinations, job.speech_ms, caps.hallucination_prone);
    if (is_seg && cfg.suppress_hallucinations && caps.prompt && !r.rejected && too_many_words(job, r.hyp)) {
        r.rejected = true;
        r.empty_reason = "guard: more words than the phrase's speech can hold";
    }
    if (r.hyp.empty() && r.empty_reason.empty()) r.empty_reason = "decoder produced no text";
    if (r.rejected) r.hyp.clear();

    // 3. A segment with plenty of voiced speech that came out empty: try the
    //    other allowed language once before giving up.
    const uint64_t evidence_ms = job.voicing_known ? job.voiced_ms : job.speech_ms;
    if (is_seg && r.hyp.empty() && multi && evidence_ms >= kRetryVoicedMs) {
        std::string other = r.runner;
        if (other.empty() || other == r.lang) {
            other.clear();
            for (const auto &l : cfg.languages)
                if (l != r.lang) {
                    other = l;
                    break;
                }
        }
        if (!other.empty()) {
            DecodeParams po = p;
            po.language = other;
            po.detect_candidates.clear();
            DecodeOutput oo;
            if (!run(po, oo)) return;
            JobResult alt;
            adopt(oo, alt);
            keep_core(job, alt.hyp, alt.seg_t0);
            apply_guard(alt, cfg.suppress_hallucinations, job.speech_ms, caps.hallucination_prone);
            if (cfg.suppress_hallucinations && caps.prompt && too_many_words(job, alt.hyp)) alt.rejected = true;
            if (!alt.rejected && !alt.hyp.empty()) {
                VOCARET_LOGF(&log_, VOCARET_LOG_INFO, "vocaret: utt %u: %s produced no text (%s); used runner-up language %s",
                       job.utt_id, r.lang.c_str(), r.empty_reason.c_str(), other.c_str());
                r.runner = r.lang;
                r.runner_p = r.lang_conf;
                r.lang = other;
                r.lang_conf = prob_of(lid1.empty() ? out.lang_probs : lid1, other);
                r.lang_decided = true;
                r.hyp = std::move(alt.hyp);
                r.seg_t0 = std::move(alt.seg_t0);
                r.mean_p = alt.mean_p;
                r.avg_logprob = alt.avg_logprob;
                r.max_no_speech = alt.max_no_speech;
                r.rejected = false;
                r.empty_reason.clear();
            }
        }
    }
    if (is_seg && r.hyp.empty() && evidence_ms >= kRetryVoicedMs)
        VOCARET_LOGF(&log_, VOCARET_LOG_INFO, "vocaret: utt %u: %llu ms of %s speech produced no text: %s", job.utt_id,
               static_cast<unsigned long long>(evidence_ms), job.voicing_known ? "voiced" : "VAD",
               r.empty_reason.c_str());
    VOCARET_LOGF(&log_, VOCARET_LOG_DEBUG,
           "vocaret: %s decode utt %u: window %zu ms, lang %s, mean_p %.2f, avg_logprob %.2f, no_speech %.2f, "
           "repetition %d, rejected %d%s%s, %zu words, cut %zu/%zu/%zu (loop/echo/crammed), audio_ctx %d, "
           "%d pass(es), %.0f ms + LID %.0f ms",
           job.kind == JobKind::Final ? "final" : (is_seg ? "commit" : "partial"), job.utt_id, n / kSamplesPerMs,
           r.lang.c_str(), r.mean_p, r.avg_logprob, r.max_no_speech, r.repetition ? 1 : 0, r.rejected ? 1 : 0,
           r.rejected ? " " : "", r.rejected ? r.empty_reason.c_str() : "", r.hyp.size(), cut_words[0], cut_words[1],
           cut_words[2], r.audio_ctx, r.passes, r.decode_ms, r.lid_ms);
}

// -------------------------------------------------------------- publish ---

namespace {

uint32_t clamp_u32(int64_t v) { return v < 0 ? 0u : (v > 0xFFFFFFFFll ? 0xFFFFFFFFu : static_cast<uint32_t>(v)); }

// End of the settled part of the running transcript: up to the last FINAL's
// closing punctuation, or with self-correction up to the last FINAL itself
// (the next one may correct it).
size_t transcript_stable_end(const Session &s) {
    if ((s.cfg.cleanup & kCleanSelfCorrection) && s.final_start_pos != std::string::npos) return s.final_start_pos;
    return s.final_close_pos != std::string::npos ? s.final_close_pos : s.transcript.size();
}

// Utterance-relative word times -> the session's audio clock.
void to_session_clock(std::vector<Word> &words, const UttText &tr) {
    const int64_t base = static_cast<int64_t>(tr.start_sample / kSamplesPerMs);
    for (auto &w : words) {
        const int64_t t0 = base + std::max<int64_t>(0, w.t0_ms);
        const int64_t t1 = base + std::max<int64_t>(std::max<int64_t>(0, w.t0_ms), w.t1_ms);
        w.t0_ms = static_cast<int32_t>(clamp_u32(t0));
        w.t1_ms = static_cast<int32_t>(clamp_u32(t1));
    }
}

// Display words of an open utterance and the length of its settled prefix:
// committed phrases, then each provisional phrase's promised words while
// every earlier word is settled, then the live window's stable words.
std::vector<Word> display_words(const UttText &tr, const LiveWindow &w, size_t *n_settled) {
    std::vector<Word> all = tr.committed;
    size_t settled = tr.committed.size();
    bool contiguous = true;
    for (const auto &p : tr.pending) {
        if (contiguous) {
            settled += p.n_promised;
            if (p.n_promised < p.words.size()) contiguous = false;
        }
        all.insert(all.end(), p.words.begin(), p.words.end());
    }
    if (contiguous) settled += w.stab.stable.size();
    all.insert(all.end(), w.stab.stable.begin(), w.stab.stable.end());
    all.insert(all.end(), w.stab.tail.begin(), w.stab.tail.end());
    *n_settled = settled;
    return all;
}

constexpr size_t kMaxSeamOverlapWords = 8;

// Same word up to an inflected ending ("primitivem" / "primitiven").
bool similar_word(const std::string &a, const std::string &b) {
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    const size_t m = std::min(a.size(), b.size());
    if (m < 5) return false;
    size_t p = 0;
    while (p < m && a[p] == b[p]) ++p;
    return p * 4 >= m * 3 && std::max(a.size(), b.size()) - p <= 2;
}

// Seam context can make the words just after a cut appear at the end of the
// committed phrase too (imprecise word times put them before the cut), or
// whisper repeats the end of its prompt: drop the longest (<= 8 words) prefix
// of the next phrase that repeats the committed text's suffix, when it lies
// within the seam context of it.
void drop_seam_duplicate(const std::vector<Word> &committed, std::vector<Word> &hyp) {
    if (committed.empty() || hyp.empty()) return;
    const int32_t window_ms = static_cast<int32_t>(seam_context_ms()) + 500;
    for (size_t n = std::min<size_t>({kMaxSeamOverlapWords, committed.size(), hyp.size()}); n >= 1; --n) {
        // First and last word must match; in a run of 4+ words a quarter may
        // differ (the two decodes of the same audio disagree on small words).
        size_t mismatches = 0;
        for (size_t k = 0; k < n; ++k) {
            const Word &a = committed[committed.size() - n + k];
            const Word &b = hyp[k];
            if (!similar_word(a.norm, b.norm)) {
                if (k == 0 || k + 1 == n) mismatches = n;
                else ++mismatches;
            }
        }
        const bool same = n >= 4 ? mismatches * 4 <= n : mismatches == 0;
        if (same && hyp[0].t0_ms <= committed.back().t1_ms + window_ms) {
            hyp.erase(hyp.begin(), hyp.begin() + static_cast<std::ptrdiff_t>(n));
            if (!hyp.empty()) hyp.front().sep.clear();
            return;
        }
    }
}

bool emit_partial(Session &s, LiveWindow &w, float confidence, uint32_t decode_ms) {
    UttText &tr = *w.tr;
    size_t n_settled = 0;
    std::vector<Word> all = display_words(tr, w, &n_settled);
    std::string text = join_words(all);
    std::string verbatim;
    uint32_t stable_bytes = static_cast<uint32_t>(join_words(all, 0, n_settled).size());
    // Cleanup on partials: only the rules that never change settled text.
    const uint32_t pmask = s.cfg.cleanup & (kCleanPartialSafe | kCleanSpokenPunctuation);
    // The language read from the words, where the backend reports none.
    const bool lang_from_words = tr.lang_from_text && s.cfg.languages.size() > 1;
    LanguageGuess guess;
    bool guessed = false;
    const auto guessed_language = [&]() -> const LanguageGuess & {
        if (!guessed) guess = guess_language(all, s.cfg.languages);
        guessed = true;
        return guess;
    };
    if (pmask && !all.empty()) {
        std::string lang = tr.lang_decided ? tr.lang : s.last_lang;
        if (lang_from_words && guessed_language().decided) lang = guess.lang;
        const CleanupResult ca = cleanup_words(all, pmask, lang);
        if (ca.changed) {
            verbatim = text;
            text = join_words(ca.kept);
            const std::vector<Word> settled(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(n_settled));
            const std::string st = join_words(cleanup_words(settled, pmask, lang).kept);
            size_t k = 0;
            while (k < st.size() && k < text.size() && st[k] == text[k]) ++k;
            stable_bytes = static_cast<uint32_t>(utf8_floor(text, k)); // never inside a character
        }
    }
    // The settled prefix never shrinks within an utterance.
    if (stable_bytes < w.last_partial_stable && text.compare(0, w.last_partial_stable, w.last_partial_text, 0,
                                                             w.last_partial_stable) == 0)
        stable_bytes = w.last_partial_stable;
    if (text.empty() || (text == w.last_partial_text && stable_bytes == w.last_partial_stable)) return false;
    w.last_partial_text = text;
    w.last_partial_stable = stable_bytes;
    EventSpec ev;
    ev.kind = VOCARET_EVENT_PARTIAL;
    ev.utterance_id = tr.id;
    ev.has_verbatim = !verbatim.empty();
    ev.verbatim_text = std::move(verbatim);
    // Transcript: the finals so far, then this partial. Everything up to the
    // last FINAL's closing punctuation is settled (that may still change).
    ev.transcript = s.transcript;
    // Finished utterances only: the utterance in progress (even its settled
    // words) is live until its FINAL, which the FINAL-only cleanup rules or a
    // rejection may change; nor is the separator before it settled.
    ev.transcript_stable = static_cast<uint32_t>(transcript_stable_end(s));
    if (!ev.transcript.empty()) ev.transcript += " ";
    ev.transcript += text;
    ev.text = std::move(text);
    ev.stable_bytes = stable_bytes;
    ev.language = tr.lang_decided ? tr.lang : "";
    ev.language_confidence = tr.lang_decided ? tr.lang_conf : 0.0f;
    if (lang_from_words && guessed_language().decided) {
        ev.language = guess.lang;
        ev.language_confidence = guess.confidence;
    }
    ev.confidence = confidence;
    ev.audio_start_ms = static_cast<uint32_t>(tr.start_sample / kSamplesPerMs);
    ev.audio_end_ms = static_cast<uint32_t>((w.start_sample + w.audio.size()) / kSamplesPerMs);
    ev.decode_ms = decode_ms;
    return s.enqueue(std::move(ev));
}

// Appends a FINAL to the session's running transcript and sets its join.
// With context carry the decode of this utterance re-read the end of the
// previous one: if the model did not end a sentence there, the previous
// FINAL's closing punctuation was a pause and is replaced in the transcript
// by what the model wrote in context ("," or nothing).
// With `replace` the FINAL's text is the corrected previous FINAL plus this
// one, and takes the previous FINAL's place.
void append_transcript(Session &s, const UttText &tr, EventSpec &ev, bool replace) {
    if (ev.text.empty()) ev.join = VOCARET_JOIN_NONE; // nothing to join
    if (!ev.text.empty()) {
        if (replace && s.final_start_pos != std::string::npos) {
            s.transcript.resize(s.final_start_pos);
            if (!s.transcript.empty()) s.transcript += ' ';
            ev.join = VOCARET_JOIN_REPLACE;
        } else if (s.transcript.empty()) {
            ev.join = VOCARET_JOIN_FIRST;
            s.final_start_pos = 0;
        } else {
            bool cont;
            if (tr.ctx_join_known) {
                cont = !tr.ctx_sentence_end;
            } else {
                const char last = s.transcript.back();
                cont = !(last == '.' || last == '!' || last == '?');
            }
            ev.join = cont ? VOCARET_JOIN_CONTINUE : VOCARET_JOIN_SENTENCE;
            if (cont && tr.ctx_join_known && s.final_close_pos != std::string::npos) {
                std::string repl;
                for (char c : tr.ctx_last_punct)
                    if (c == ',' || c == ';' || c == ':') repl += c;
                s.transcript.replace(s.final_close_pos, s.transcript.size() - s.final_close_pos, repl.substr(0, 1));
            }
            s.final_start_pos = s.transcript.size();
            s.transcript += ' ';
        }
        s.transcript += ev.text;
        size_t e = s.transcript.size();
        while (e > 0 && (s.transcript[e - 1] == '.' || s.transcript[e - 1] == '!' || s.transcript[e - 1] == '?')) --e;
        s.final_close_pos = e < s.transcript.size() ? e : std::string::npos;
    }
    ev.transcript = s.transcript;
    ev.transcript_stable = static_cast<uint32_t>(transcript_stable_end(s));
}

void adopt_language(UttText &tr, const JobResult &r) {
    // (Also takes what a context decode showed about the previous utterance's
    // end; only the utterance's first segment decodes with that context.)
    if (r.ctx == 1 && r.ctx_join_known && !tr.ctx_join_known) {
        tr.ctx_join_known = true;
        tr.ctx_sentence_end = r.ctx_sentence_end;
        tr.ctx_last_punct = r.ctx_last_punct;
    }
    if (r.lang_decided && !tr.lang_decided) {
        tr.lang_decided = true;
        tr.lang = r.lang;
        tr.lang_conf = r.lang_conf;
        tr.runner_lang = r.runner;
        tr.runner_p = r.runner_p;
    }
}

} // namespace

void Engine::publish(Job &job, JobResult &r) {
    Session &s = *job.session;
    bool notify = false;
    char info[256] = {0}; // logged after the session lock is released (never log under a lock)
    if (!job.speculative && take_fault(kFaultPublish)) throw std::bad_alloc(); // tests: a FINAL publish fails
    {
        std::lock_guard<std::mutex> lk(s.m);
        if (job.speculative) {
            finish_spec_locked(s, job, &r);
            return;
        }
        if (job.kind == JobKind::Partial) {
            if (s.part_inflight.get() == &job) s.part_inflight.reset();
        } else if (s.seg_inflight.get() == &job) {
            s.seg_inflight.reset();
        }
        const bool current = job.epoch == s.epoch && !s.closed.load() && !s.engine_gone && !s.cancelled;
        if (!current) return; // stale generation / cancelled: dropped
        // Engine destroy aborts running decodes. Publishing an aborted one
        // would queue a spurious ERROR, a FINAL cut down to the committed
        // words and FINISHED, just before poll reports VOCARET_ERR_SHUTDOWN.
        // (A decode that completed is still published: its text is real.)
        if (r.aborted && shutdown_.load()) return;
        s.reserved -= std::min(s.reserved, job.reserved);
        job.reserve_released = true;
        UttText &tr = *job.tr;

        if (job.kind == JobKind::Partial) {
            if (r.aborted) {
                note_partial_skipped();
                return;
            }
            const double dur = r.decode_ms + r.lid_ms;
            s.partial_ema_ms = s.partial_ema_ms <= 0 ? dur : 0.5 * s.partial_ema_ms + 0.5 * dur;
            if (!s.live || s.live->wid != job.wid) return; // window cut or utterance sealed meanwhile
            LiveWindow &w = *s.live;
            if (r.failed) {
                EventSpec ev;
                ev.kind = VOCARET_EVENT_ERROR;
                ev.status = r.status;
                ev.message = r.error;
                ev.utterance_id = tr.id;
                notify = s.enqueue(std::move(ev)) || notify;
            } else if (!r.gated) {
                adopt_language(tr, r);
                const int32_t window_end_ms =
                    static_cast<int32_t>(job.window_offset_ms + job.window.size() / kSamplesPerMs);
                // Agreement only settles words when partials come from the
                // final model; with a draft model only committed text settles.
                if (job.tail_keep_ms >= 0) {
                    // Tail partial: the settled words before the tail, then the
                    // decode's words once it has had enough left context. Only
                    // partials change `stable` and one runs at a time, so it is
                    // what the job was cut against.
                    std::vector<Word> full;
                    for (const auto &x : w.stab.stable)
                        if (x.t1_ms >= 0 && x.t1_ms <= job.tail_keep_ms) full.push_back(x);
                    const int32_t from_ms = full.empty() ? job.window_offset_ms : full.back().t1_ms;
                    for (const auto &x : r.hyp)
                        if (x.t0_ms >= from_ms - 40) full.push_back(x);
                    r.hyp = std::move(full);
                }
                // Clamped at 0: a negative bound means "no bound" to the
                // stabilizer, which would let words settle in the first second.
                stab_update_partial(w.stab, r.hyp, s.agreement_stability && tr.lang_decided,
                                    std::max<int32_t>(0, window_end_ms - kStableRightContextMs));
                notify = emit_partial(s, w, r.mean_p, static_cast<uint32_t>(dur)) || notify;
            }
        } else if (job.kind == JobKind::Commit) {
            SegmentReq &g = *job.seg;
            adopt_language(tr, r);
            tr.decode_ms += r.decode_ms + r.lid_ms;
            std::vector<Word> words = g.promised;
            if (r.failed || r.aborted) {
                EventSpec ev;
                ev.kind = VOCARET_EVENT_ERROR;
                ev.status = r.aborted ? VOCARET_ERR_CANCELLED : (r.status == VOCARET_OK ? VOCARET_ERR_BACKEND : r.status);
                ev.message = r.aborted ? "commit decode aborted" : r.error;
                ev.utterance_id = tr.id;
                notify = s.enqueue(std::move(ev)) || notify;
                // Keep the provisional text so nothing the user said is lost.
                for (const auto &pe : tr.pending)
                    if (pe.seq >= g.first_seq && pe.seq <= g.last_seq)
                        words.insert(words.end(),
                                     pe.words.begin() + static_cast<std::ptrdiff_t>(std::min(pe.n_promised, pe.words.size())),
                                     pe.words.end());
            } else if (!r.hyp.empty()) {
                bool reliable = false, exact = false;
                std::vector<Word> tail = align_after_stable(g.promised, r.hyp, &reliable, &exact);
                if (!reliable && !g.promised.empty() && g.promised.back().t1_ms >= 0) {
                    const int32_t cut = g.promised.back().t1_ms - 150;
                    tail.clear();
                    for (const auto &x : r.hyp)
                        if (x.t0_ms >= cut) tail.push_back(x);
                }
                words.insert(words.end(), tail.begin(), tail.end());
            }
            drop_seam_duplicate(tr.committed, words);
            tr.committed.insert(tr.committed.end(), words.begin(), words.end());
            while (!tr.pending.empty() && tr.pending.front().seq >= g.first_seq && tr.pending.front().seq <= g.last_seq)
                tr.pending.pop_front();
            job.text_applied = true;
            audio_ms_total_ += (g.core_to - g.core_from) / kSamplesPerMs;
            live_counters().commits++;
            if (s.live && s.live->tr == job.tr) notify = emit_partial(s, *s.live, r.mean_p, 0) || notify;
        } else {
            SegmentReq &g = *job.seg;
            adopt_language(tr, r);
            tr.decode_ms += r.decode_ms + r.lid_ms;
            std::vector<Word> words = tr.committed;
            if (r.failed || r.aborted) {
                EventSpec er;
                er.kind = VOCARET_EVENT_ERROR;
                er.status = r.aborted ? VOCARET_ERR_CANCELLED : (r.status == VOCARET_OK ? VOCARET_ERR_BACKEND : r.status);
                er.message = r.aborted ? "final decode aborted" : r.error;
                er.utterance_id = tr.id;
                notify = s.enqueue(std::move(er)) || notify;
            } else {
                drop_seam_duplicate(tr.committed, r.hyp);
                words.insert(words.end(), r.hyp.begin(), r.hyp.end());
            }
            if (tr.lang_from_text && s.cfg.languages.size() > 1) {
                // No language identification in this backend: estimate it from
                // the text; when inconclusive keep the previous utterance's.
                const LanguageGuess lg = guess_language(words, s.cfg.languages);
                if (lg.decided) {
                    tr.lang = lg.lang;
                    tr.lang_conf = lg.confidence;
                } else {
                    tr.lang = s.last_lang;
                    tr.lang_conf = 0.0f;
                }
            }
            // The guard also applies to the utterance as a whole.
            if (s.cfg.suppress_hallucinations && s.backend->caps().hallucination_prone && !words.empty() &&
                classify_hallucination(join_words(words)) == HallucinationTier::Strong) {
                std::snprintf(info, sizeof(info), "vocaret: utt %u: whole utterance is a known hallucination line",
                              tr.id);
                words.clear();
            }
            if (s.cfg.suppress_hallucinations && !words.empty() && words.size() <= kNoiseMaxWords) {
                bool sure = false;
                for (const auto &w : words)
                    if (w.conf >= kNoiseConf || (w.flags & VOCARET_WORD_FLAG_VOCABULARY)) sure = true;
                if (!sure) {
                    std::snprintf(info, sizeof(info), "vocaret: utt %u: dropped as noise ('%s', every word unsure)",
                                  tr.id, join_words(words).c_str());
                    words.clear();
                }
            }
            EventSpec ev;
            ev.kind = VOCARET_EVENT_FINAL;
            ev.utterance_id = tr.id;
            // Vocabulary terms are flagged first: the cleanup never removes them.
            if (job.context && !job.context->vocab.empty()) {
                for (const auto &term : job.context->vocab) {
                    std::vector<Word> tw = split_words(term);
                    fill_norms(tw);
                    if (tw.empty()) continue;
                    for (size_t i = 0; i + tw.size() <= words.size(); ++i) {
                        bool m = true;
                        for (size_t k = 0; k < tw.size() && m; ++k) m = words[i + k].norm == tw[k].norm;
                        if (m)
                            for (size_t k = 0; k < tw.size(); ++k) words[i + k].flags |= VOCARET_WORD_FLAG_VOCABULARY;
                    }
                }
            }
            for (auto &w : words)
                if (w.conf < kUncertainWord) w.flags |= VOCARET_WORD_FLAG_UNCERTAIN;
            bool replace = false; // this FINAL corrects and replaces the previous one
            {
                const bool ml = s.backend->multilingual();
                const std::string clang =
                    ml ? (tr.lang_decided ? tr.lang : (r.lang.empty() ? job.lang : r.lang)) : "en";
                std::vector<Word> kept = words;
                // "...sessions to Redis." <pause> "No wait, actually Postgres.": the
                // correction arrived as its own utterance. Clean both together and,
                // if the repair reaches into the previous FINAL, replace it.
                if ((s.cfg.cleanup & kCleanSelfCorrection) && !s.final_words.empty() && !words.empty() &&
                    tr.start_sample >= s.final_end_sample &&
                    (tr.start_sample - s.final_end_sample) / kSamplesPerMs < kCorrectionWindowMs &&
                    starts_with_correction(words, clang)) {
                    std::vector<Word> cur = words;
                    to_session_clock(cur, tr);
                    if (cur.front().sep.empty()) cur.front().sep = " ";
                    std::vector<Word> merged = s.final_words;
                    merged.insert(merged.end(), cur.begin(), cur.end());
                    CleanupResult cr = cleanup_words(merged, s.cfg.cleanup, clang);
                    for (size_t i = 0; i < s.final_words.size() && i < cr.all.size(); ++i)
                        if (cr.all[i].flags & VOCARET_WORD_FLAG_REMOVED) replace = true;
                    if (replace) {
                        ev.has_verbatim = true;
                        ev.verbatim_text = join_words(merged);
                        kept = std::move(cr.kept);
                        words = std::move(cr.all);
                        ev.command = cr.command;
                        ev.command_target = std::move(cr.command_target);
                        ev.command_replacement = std::move(cr.command_replacement);
                        ev.command_said = std::move(cr.command_said);
                    }
                }
                if (!replace && s.cfg.cleanup && !words.empty()) {
                    CleanupResult cr = cleanup_words(words, s.cfg.cleanup, clang);
                    if (cr.changed) {
                        ev.has_verbatim = true;
                        ev.verbatim_text = join_words(words);
                        kept = std::move(cr.kept);
                        words = std::move(cr.all);
                    }
                    ev.command = cr.command;
                    ev.command_target = std::move(cr.command_target);
                    ev.command_replacement = std::move(cr.command_replacement);
                    ev.command_said = std::move(cr.command_said);
                }
                ev.text = join_words(kept);
                double conf = 0;
                for (const auto &w : kept) conf += w.conf;
                ev.confidence = kept.empty() ? 0.0f : float(conf / kept.size());
                if (ev.command) {
                    // The host edits its draft now: a later correction must not
                    // reach back across the command.
                    s.final_words.clear();
                } else if (!kept.empty()) {
                    s.final_words = std::move(kept);
                    if (!replace) to_session_clock(s.final_words, tr);
                    s.final_end_sample = tr.end_sample;
                }
            }
            ev.stable_bytes = static_cast<uint32_t>(ev.text.size());
            append_transcript(s, tr, ev, replace);
            if (s.cfg.word_details) {
                if (!replace) to_session_clock(words, tr); // a replace is on the session clock already
                ev.words = std::move(words);
                ev.with_words = true;
            }
            const bool multilingual = s.backend->multilingual();
            const std::string lang =
                multilingual ? (tr.lang_decided ? tr.lang : (r.lang.empty() ? job.lang : r.lang)) : "en";
            ev.language = lang;
            if (!multilingual || s.cfg.languages.size() == 1) ev.language_confidence = 1.0f;
            else ev.language_confidence = tr.lang_decided ? tr.lang_conf : 0.0f;
            if (multilingual && tr.lang_decided) s.last_lang = tr.lang;
            ev.audio_start_ms = static_cast<uint32_t>(tr.start_sample / kSamplesPerMs);
            ev.audio_end_ms = static_cast<uint32_t>(tr.end_sample / kSamplesPerMs);
            ev.decode_ms = static_cast<uint32_t>(tr.decode_ms);
            const double endpoint = tr.endpoint_wall_ms > 0 ? tr.endpoint_wall_ms : now_ms();
            ev.latency_ms = static_cast<uint32_t>(std::max(0.0, now_ms() - endpoint));
            // With Silero there is no voicing measure: the VAD's speech counts.
            const uint64_t evidence = (g.voicing_known ? tr.voiced_samples : tr.speech_samples) / kSamplesPerMs;
            if (ev.text.empty() && evidence >= kRetryVoicedMs)
                std::snprintf(info, sizeof(info), "vocaret: utt %u: empty FINAL for %llu ms of %s speech (%s)", tr.id,
                              static_cast<unsigned long long>(evidence), g.voicing_known ? "voiced" : "VAD",
                              r.empty_reason.empty() ? "no text" : r.empty_reason.c_str());
            notify = s.enqueue(std::move(ev)) || notify;
            audio_ms_total_ += (g.start_sample + g.audio.size() - g.core_from) / kSamplesPerMs;
            if (s.outstanding_finals > 0) {
                s.outstanding_finals--;
                s.finals_done++; // a pending flush() waits for this count (ingest.cpp queues FLUSHED)
            }
            job.text_applied = true; // FINAL queued and counted: a throw after this must not repeat it
            // With a flush pending, FLUSHED comes first: the ingest thread
            // (kicked below) queues it, then FINISHED.
            if (s.finishing && s.ingest_drained && s.outstanding_finals == 0 && s.flush_waits.empty() &&
                s.state != VOCARET_STATE_FINISHED) {
                EventSpec fin;
                fin.kind = VOCARET_EVENT_FINISHED;
                fin.utterance_id = s.last_utt_id;
                notify = s.enqueue(std::move(fin)) || notify;
                s.state = VOCARET_STATE_FINISHED;
            }
        }
        s.update_state_locked();
    }
    if (info[0]) VOCARET_LOGF(&log_, VOCARET_LOG_INFO, "%s", info);
    if (notify) s.fire_notify();
    if (job.kind != JobKind::Partial) kick_ingest(job.session); // may be waiting to queue the next segment
}

} // namespace vocaret
