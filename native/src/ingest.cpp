// Ingest thread: input queue -> 16 kHz -> VAD -> endpointing -> decode requests.
//
// Per round a session gets at most kRoundMs of input. Frames are VAD-scored
// outside the session lock, then applied under it one by one; a frame that
// would need to queue a segment (endpoint, forced cut) while the segment
// queue is full (or the event queue lacks room) stops the round without
// consuming the frame. Unconsumed input then backs up into the bounded input
// queue, where the overrun policy applies.
//
// Phrases: inside an utterance, a pause of commit_pause_ms after
// commit_min_speech_ms of speech cuts the live window in the middle of the
// pause and queues the phrase as a COMMIT for the final model; the window
// restarts after the cut. The commit stays "not ready" until it has
// kSeamContextMs of audio after the cut (or the endpoint / a forced cut comes
// first).
// The endpoint queues the remaining phrase as the FINAL. Reaching
// max_utterance_ms cuts at the quietest recent point (also a commit; the
// utterance continues).
#include "engine.h"

#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <new>

namespace vocaret {

namespace {

constexpr uint32_t kRoundMs = 200;
constexpr size_t kIngestReserve = 3;      // SPEECH_END + SPEECH_START + OVERRUN
constexpr uint32_t kTailMs = 200;         // audio kept after the last speech frame
constexpr uint32_t kMinPartialWindowMs = 400;
constexpr uint32_t kPartialStepMs = 100;
constexpr uint32_t kOnsetGapMs = 60;      // dropouts tolerated while confirming onset
constexpr uint32_t kCutSearchMs = 3000;   // forced cut looks for the quietest point here
// Onset back-dating: a VAD confirms speech late (Silero's probability rises
// a few hundred ms into a word, more so with its state fresh after a reset),
// so the utterance start is moved back through the contiguous stretch of
// audio that is clearly above the recent noise floor, at most this far.
constexpr uint32_t kOnsetLookbackMs = 1000;
// Context carry: the next utterance's decode sees up to this much audio before
// its start, if at least kContextMinPrevMs of it is the previous utterance.
constexpr uint32_t kUtteranceContextMs = 3000;
constexpr uint32_t kContextMinPrevMs = 500;
constexpr float kOnsetActiveDb = 6.0f;    // above the quietest 20 ms in the ring
constexpr float kOnsetBelowSpeechDb = 30.0f; // ... and at most this far below the confirmed speech
// Speech this close to the stream start (back-dated onset) keeps
// the stream start: the ring may hold no quiet audio to measure a floor in.
constexpr uint32_t kStreamStartMs = 300;
constexpr uint32_t kOnsetMarginMs = 100;  // audio kept before a back-dated onset
// Silero is "cold" for this long after its state was reset.
constexpr uint32_t kColdVadMs = 1000;

inline uint32_t ms_to_samples(uint32_t ms) { return ms * kSamplesPerMs; }

float rms_db(const float *x, size_t n) {
    double s = 0;
    for (size_t i = 0; i < n; ++i) s += double(x[i]) * x[i];
    return 10.0f * std::log10(float(s / std::max<size_t>(1, n)) + 1e-10f);
}

void ring_push(IngestState &is, const float *x, size_t n) {
    is.ring.insert(is.ring.end(), x, x + n);
    if (is.ring.size() > is.ring_cap + 8192) {
        is.ring.erase(is.ring.begin(), is.ring.end() - static_cast<std::ptrdiff_t>(is.ring_cap));
    }
}
uint64_t ring_start(const IngestState &is) {
    const size_t avail = std::min(is.ring.size(), is.ring_cap);
    return is.clock - avail;
}

void reset_ingest(Session &s, IngestState &is, uint64_t epoch, Engine &eng) {
    const SessionConfig &cfg = s.cfg;
    is.epoch = epoch;
    is.rs.configure(static_cast<int>(cfg.input_rate), kSampleRate);
    is.staging.clear();
    is.frames.clear();
    is.frame_probs.clear();
    is.frame_voiced.clear();
    is.frames_consumed = 0;
    is.clock = 0;
    is.flushed = false;
    is.cut_due = false;
    is.ring.clear();
    is.ring_cap = ms_to_samples(cfg.pre_roll_ms + cfg.min_speech_ms + kOnsetGapMs + 100 + kOnsetLookbackMs);
    // Utterance context: the ring also keeps the audio before an onset that
    // the next utterance's decode gets as left context.
    if (s.backend && s.backend->caps().audio_context) is.ring_cap += ms_to_samples(utterance_context_ms());
    is.in_utt = false;
    is.run_start = 0;
    is.speech_run = 0;
    is.run_voiced = 0;
    is.gap_run = 0;
    is.silence_started = false;
    is.silence_run = 0;
    is.last_speech_end = 0;
    is.last_utt_end = 0;
    is.pause_cut_done = false;
    is.pending_skip = 0;
    is.gap_unreported = 0;
    is.vad_context_start = 0;
    is.report_vad_error = false;
    is.vad_gain.reset();
    if (!is.vad) {
        if (cfg.vad_mode == VOCARET_VAD_SILERO) {
            auto v = SileroVad::create(eng.silero_model());
            if (v) {
                is.vad = std::move(v);
                is.silero = true;
            } else {
                is.report_vad_error = true;
            }
        }
        if (!is.vad) {
            is.vad.reset(new EnergyVad());
            is.silero = false;
        }
    } else {
        is.vad->reset();
    }
    is.frame = is.vad->frame_samples();
}

// Where speech really began, given the VAD's confirmed onset: walk back from
// `onset` in 20 ms steps while the audio stays kOnsetActiveDb above the
// quietest 20 ms of the ring (the local noise floor) and within
// kOnsetBelowSpeechDb of the confirmed speech, at most kOnsetLookbackMs and
// never before the ring or `not_before`.
uint64_t backdate_onset(const IngestState &is, uint64_t onset, uint64_t not_before) {
    const size_t avail = std::min(is.ring.size(), is.ring_cap);
    if (avail == 0 || onset <= not_before) return onset;
    const uint64_t r0 = is.clock - avail; // session sample of ring element (size - avail)
    const float *base = is.ring.data() + (is.ring.size() - avail);
    const size_t step = ms_to_samples(20);
    if (onset < r0 + step) return onset;
    // Active = above the noise floor AND within kOnsetBelowSpeechDb of the
    // confirmed speech's level (so a click or breath well below the speech
    // does not pull the start back).
    float floor_db = 1e9f, speech_db = -1e9f;
    for (size_t p = 0; p + step <= avail; p += step) {
        const float db = rms_db(base + p, step);
        floor_db = std::min(floor_db, db);
        if (r0 + p >= onset) speech_db = std::max(speech_db, db);
    }
    const float active_db = std::max(floor_db + kOnsetActiveDb, speech_db - kOnsetBelowSpeechDb);
    const uint64_t limit = std::max<uint64_t>({r0, not_before, onset > ms_to_samples(kOnsetLookbackMs)
                                                                    ? onset - ms_to_samples(kOnsetLookbackMs)
                                                                    : 0});
    uint64_t start = onset;
    while (start >= limit + step) {
        const uint64_t c = start - step;
        if (rms_db(base + (c - r0), step) < active_db) break;
        start = c;
    }
    return start;
}

// Position (centre of the quietest 20 ms window, 10 ms hop) in audio[lo, hi).
size_t quietest_point(const std::vector<float> &audio, size_t lo, size_t hi) {
    const size_t win = ms_to_samples(20), hop = ms_to_samples(10);
    size_t best = hi;
    float best_db = 1e9f;
    for (size_t p = lo; p + win <= hi; p += hop) {
        float db = rms_db(audio.data() + p, win);
        if (db < best_db) {
            best_db = db;
            best = p + win / 2;
        }
    }
    return best;
}

struct Effects {
    bool notify = false;
    bool sched = false;
    bool seg_queued = false;
};

void emit(Session &s, EventSpec ev, Effects &fx) {
    if (s.enqueue(std::move(ev))) fx.notify = true;
}

// The pending (not yet ready) commit of the live utterance, if any. It is
// always the last queued segment: the next cut needs more speech than the
// right context takes to arrive, and an endpoint or forced cut readies it.
SegmentReq *pending_commit(Session &s) {
    if (s.segq.empty() || !s.live) return nullptr;
    SegmentReq &b = *s.segq.back();
    return (!b.ready && b.tr == s.live->tr) ? &b : nullptr;
}

void make_ready(SegmentReq &g, Effects &fx) {
    g.ready = true;
    g.right_need = 0;
    fx.sched = fx.seg_queued = true;
}

// Appends live audio to a pending commit's right context.
void feed_right_context(Session &s, const float *x, size_t n, Effects &fx) {
    SegmentReq *g = pending_commit(s);
    if (!g) return;
    const size_t k = std::min(n, g->right_need);
    g->audio.insert(g->audio.end(), x, x + k);
    g->right_need -= k;
    if (g->right_need == 0) make_ready(*g, fx);
}

// Left context for the window that starts at a cut: the last seam-context
// samples of (left + audio[0, cut_rel)) of the window being cut.
std::vector<float> left_context(const LiveWindow &w, size_t cut_rel) {
    const size_t want = ms_to_samples(seam_left_ms());
    std::vector<float> out;
    if (want == 0) return out;
    const size_t from_audio = std::min(want, cut_rel);
    const size_t from_left = std::min(want - from_audio, w.left.size());
    out.reserve(from_left + from_audio);
    out.insert(out.end(), w.left.end() - static_cast<std::ptrdiff_t>(from_left), w.left.end());
    out.insert(out.end(), w.audio.begin() + static_cast<std::ptrdiff_t>(cut_rel - from_audio),
               w.audio.begin() + static_cast<std::ptrdiff_t>(cut_rel));
    return out;
}

std::unique_ptr<LiveWindow> new_window(Session &s, IngestState &is, const std::shared_ptr<UttText> &tr,
                                       uint64_t start_sample) {
    auto w = std::make_unique<LiveWindow>();
    w->tr = tr;
    w->wid = s.next_wid++;
    w->start_sample = start_sample;
    w->voicing_known = !is.silero;
    w->audio.reserve(ms_to_samples(std::min<uint32_t>(s.cfg.max_utterance_ms, 8000)));
    return w;
}

void open_utterance(Session &s, IngestState &is, uint64_t start, Effects &fx, uint64_t run_start = 0,
                    uint32_t run = 0, uint32_t run_voiced = 0) {
    auto tr = std::make_shared<UttText>();
    tr->id = s.next_utt_id++;
    s.last_utt_id = tr->id;
    const uint64_t rs = ring_start(is);
    if (start < rs) start = rs;
    tr->start_sample = start;
    // A single allowed language is pinned from the start.
    if (s.cfg.languages.size() == 1 || !s.backend->multilingual()) {
        tr->lang_decided = true;
        tr->lang = s.backend->multilingual() ? s.cfg.languages[0] : "en";
        tr->lang_conf = 1.0f;
    } else if (!s.backend->caps().language_select) {
        // The model transcribes whatever is spoken (Parakeet): nothing to
        // decide before decoding, so stabilisation need not wait. The language
        // reported is estimated from the text (decode.cpp); until then the
        // previous utterance's.
        tr->lang_decided = true;
        tr->lang_from_text = true;
        tr->lang = s.last_lang;
        tr->lang_conf = 0.0f;
    }
    auto w = new_window(s, is, tr, start);
    const size_t n = static_cast<size_t>(is.clock - start);
    if (n > 0) w->audio.assign(is.ring.end() - static_cast<std::ptrdiff_t>(n), is.ring.end());
    // Context carry (transducer backends): the commit/final decodes of this
    // utterance also see the end of the previous one and the pause, and keep
    // only the words that start after `start`. Only while the previous
    // utterance is close (its speech in the context); never across a reset or
    // a DROP_OLDEST gap (both clear the ring).
    const uint64_t ctx = ms_to_samples(utterance_context_ms());
    if (ctx > 0 && s.backend->caps().audio_context && is.last_utt_end > 0 && start > is.last_utt_end) {
        const uint64_t ring_from = ring_start(is);
        const uint64_t from = std::max<uint64_t>(ring_from, start > ctx ? start - ctx : 0);
        if (is.last_utt_end >= from + ms_to_samples(kContextMinPrevMs)) {
            const size_t a = is.ring.size() - static_cast<size_t>(is.clock - from);
            const size_t b = is.ring.size() - static_cast<size_t>(is.clock - start);
            w->left.assign(is.ring.begin() + static_cast<std::ptrdiff_t>(a), is.ring.begin() + static_cast<std::ptrdiff_t>(b));
        }
    }
    // Frame marks for the pre-roll: the confirmed speech run counts as speech.
    const uint32_t F = static_cast<uint32_t>(is.frame);
    const uint64_t onset_rel = run_start > start ? run_start - start : 0;
    for (uint32_t e = F; e - F < n; e += F) {
        const uint32_t end = std::min<uint32_t>(e, static_cast<uint32_t>(n));
        const bool sp = run > 0 && end > onset_rel;
        w->marks.push_back({end, uint8_t((sp ? 1 : 0) | (sp && run_voiced * 2 >= run ? 2 : 0))});
    }
    w->speech_samples = run;
    w->voiced_samples = run_voiced;
    EventSpec ev;
    ev.kind = VOCARET_EVENT_SPEECH_START;
    ev.utterance_id = tr->id;
    ev.audio_start_ms = static_cast<uint32_t>(start / kSamplesPerMs);
    ev.audio_end_ms = ev.audio_start_ms;
    s.live = std::move(w);
    is.in_utt = true;
    is.silence_started = false;
    is.silence_run = 0;
    is.pause_cut_done = false;
    is.last_speech_end = is.clock;
    emit(s, std::move(ev), fx);
}

size_t core_size(const SegmentReq &g) {
    return static_cast<size_t>(std::min<uint64_t>(g.core_to, g.start_sample + g.audio.size()) - g.core_from);
}

// Can another segment be queued right now (or merged into the last one)?
bool can_queue(const Session &s, size_t add_samples) {
    if (s.segq.size() < kMaxQueuedSegments) return true;
    const SegmentReq &b = *s.segq.back();
    return s.live && b.tr == s.live->tr && !b.final &&
           core_size(b) + add_samples <= size_t(ms_to_samples(s.cfg.max_utterance_ms));
}

// Queues a segment; a not-yet-started commit of the same utterance directly
// before it absorbs it (one decode instead of two, still in order). Merging
// joins the two phrases at their common cut: b's right context and seg's
// left context are dropped, the merged audio stays contiguous.
void queue_segment(Session &s, std::unique_ptr<SegmentReq> seg, Effects &fx) {
    if (!s.segq.empty()) {
        SegmentReq &b = *s.segq.back();
        const bool contiguous = b.core_to == seg->core_from;
        const size_t seg_core = static_cast<size_t>(
            std::min<uint64_t>(seg->core_to, seg->start_sample + seg->audio.size()) - seg->core_from);
        if (b.tr == seg->tr && !b.final && b.ready && contiguous &&
            core_size(b) + seg_core <= size_t(ms_to_samples(s.cfg.max_utterance_ms))) {
            // seg's promised words stay a prefix of the merged segment only if
            // every phrase in b was fully promised.
            bool b_fully_promised = b.first_seq != 0;
            for (const auto &p : b.tr->pending)
                if (p.seq >= b.first_seq && p.seq <= b.last_seq && p.n_promised < p.words.size())
                    b_fully_promised = false;
            b.audio.resize(static_cast<size_t>(b.core_to - b.start_sample));
            b.audio.insert(b.audio.end(), seg->audio.begin() + static_cast<std::ptrdiff_t>(seg->core_from - seg->start_sample),
                           seg->audio.end());
            b.core_to = seg->core_to;
            b.ready = seg->ready;
            b.right_need = seg->right_need;
            b.speech_samples += seg->speech_samples;
            b.voiced_samples += seg->voiced_samples;
            b.voicing_known = b.voicing_known && seg->voicing_known;
            if (seg->last_seq) {
                if (!b.first_seq) b.first_seq = seg->first_seq;
                b.last_seq = seg->last_seq;
            }
            if (b_fully_promised) b.promised.insert(b.promised.end(), seg->promised.begin(), seg->promised.end());
            if (seg->final) {
                b.final = true;
                b.endpoint_wall_ms = seg->endpoint_wall_ms;
            }
            if (b.ready) fx.sched = fx.seg_queued = true;
            return;
        }
    }
    const bool ready = seg->ready;
    s.segq.push_back(std::move(seg));
    if (ready) fx.sched = fx.seg_queued = true;
}

void abort_partial_of_window(Session &s, uint64_t wid) {
    if (s.part_inflight && s.part_inflight->wid == wid) s.part_inflight->abort.store(true);
}

// Cuts the live window at cut_rel (window-relative samples) and queues the
// phrase before it as a COMMIT. The utterance continues in a new window.
void cut_commit(Session &s, IngestState &is, size_t cut_rel, Effects &fx) {
    if (SegmentReq *p = pending_commit(s)) make_ready(*p, fx); // a forced cut overtook its right context
    LiveWindow &w = *s.live;
    UttText &tr = *w.tr;
    cut_rel = std::min(cut_rel, w.audio.size());
    // A speculative final was decoded over the whole utterance so far. Once a
    // phrase is committed the FINAL covers only what follows the cut, so that
    // result must not be adopted (it would repeat the committed text).
    if (s.spec_utt == tr.id) s.cancel_spec_locked();
    const uint64_t cut_abs = w.start_sample + cut_rel;
    const int32_t cut_ms = static_cast<int32_t>((cut_abs - tr.start_sample) / kSamplesPerMs);

    // The commit decode also sees seam context: after the cut, what is
    // already there plus the rest of kSeamContextMs as it arrives (the
    // segment stays "not ready" until then, or until the endpoint), and the
    // window's left context if one is configured (VOCARET_SEAM_LEFT_MS;
    // none by default).
    const size_t ctx = ms_to_samples(seam_context_ms());
    const size_t right_now = std::min(ctx, w.audio.size() - cut_rel);
    auto seg = std::make_unique<SegmentReq>();
    seg->final = false;
    seg->tr = w.tr;
    seg->start_sample = w.start_sample - w.left.size();
    seg->core_from = w.start_sample;
    seg->core_to = cut_abs;
    seg->audio.reserve(w.left.size() + cut_rel + ctx);
    seg->audio.assign(w.left.begin(), w.left.end());
    seg->audio.insert(seg->audio.end(), w.audio.begin(), w.audio.begin() + static_cast<std::ptrdiff_t>(cut_rel + right_now));
    seg->right_need = ctx - right_now;
    seg->ready = seg->right_need == 0;
    seg->voicing_known = w.voicing_known;
    // Speech statistics split at the cut (a forced cut carries speech over).
    std::vector<LiveWindow::FrameMark> carried_marks;
    uint64_t carried_speech = 0, carried_voiced = 0;
    {
        uint32_t prev_end = 0;
        for (const auto &mk : w.marks) {
            const uint32_t len = mk.end - std::min(mk.end, prev_end);
            if (mk.end > cut_rel) {
                carried_marks.push_back({mk.end - static_cast<uint32_t>(cut_rel), mk.flags});
                if (mk.flags & 1) carried_speech += len;
                if (mk.flags & 2) carried_voiced += len;
            }
            prev_end = mk.end;
        }
    }
    carried_speech = std::min(carried_speech, w.speech_samples);
    carried_voiced = std::min(carried_voiced, w.voiced_samples);
    seg->speech_samples = w.speech_samples - carried_speech;
    seg->voiced_samples = w.voiced_samples - carried_voiced;

    // Provisional text of the phrase: the window's words before the cut.
    // Same rule as the commit decode (keep_core): a word belongs before the cut
    // if it starts before it.
    auto before = [&](const Word &x) { return x.t0_ms < cut_ms; };
    UttText::Pending pend;
    pend.seq = tr.next_seq++;
    StabState carry;
    for (const auto &x : w.stab.stable) {
        if (before(x)) {
            pend.words.push_back(x);
            seg->promised.push_back(x);
        } else {
            carry.stable.push_back(x);
        }
    }
    pend.n_promised = pend.words.size();
    for (const auto &x : w.stab.tail) {
        if (before(x)) pend.words.push_back(x);
        else carry.tail.push_back(x);
    }
    seg->first_seq = seg->last_seq = pend.seq;
    tr.pending.push_back(std::move(pend));

    auto nw = new_window(s, is, w.tr, cut_abs);
    nw->audio.assign(w.audio.begin() + static_cast<std::ptrdiff_t>(cut_rel), w.audio.end());
    nw->left = left_context(w, cut_rel);
    nw->voicing_known = w.voicing_known;
    nw->marks = std::move(carried_marks);
    nw->speech_samples = carried_speech;
    nw->voiced_samples = carried_voiced;
    nw->stab.stable = std::move(carry.stable);
    nw->stab.tail = std::move(carry.tail);
    nw->stab.have_prev = false;
    abort_partial_of_window(s, w.wid);
    s.live = std::move(nw);
    queue_segment(s, std::move(seg), fx);
}

// Seals the utterance: the live window up to len samples becomes the FINAL
// segment. The caller has checked can_queue().
// The FINAL segment of the live window up to len samples (no side effects).
std::unique_ptr<SegmentReq> make_final_segment(const LiveWindow &w, size_t len) {
    len = std::min(len, w.audio.size());
    auto seg = std::make_unique<SegmentReq>();
    seg->final = true;
    seg->tr = w.tr;
    seg->start_sample = w.start_sample - w.left.size();
    seg->core_from = w.start_sample;
    seg->core_to = UINT64_MAX;
    seg->audio.reserve(w.left.size() + len);
    seg->audio.assign(w.left.begin(), w.left.end());
    seg->audio.insert(seg->audio.end(), w.audio.begin(), w.audio.begin() + static_cast<std::ptrdiff_t>(len));
    seg->speech_samples = w.speech_samples;
    seg->voiced_samples = w.voiced_samples;
    seg->voicing_known = w.voicing_known;
    return seg;
}

bool spec_final_enabled() {
    static const bool on = [] {
        const char *e = std::getenv("VOCARET_SPEC_FINAL");
        return !(e && e[0] == '0');
    }();
    return on;
}

void seal_utterance(Session &s, IngestState &is, size_t len, Effects &fx) {
    if (SegmentReq *p = pending_commit(s)) make_ready(*p, fx); // right context ends at the endpoint
    LiveWindow &w = *s.live;
    UttText &tr = *w.tr;
    len = std::min(len, w.audio.size());
    auto seg = make_final_segment(w, len);
    seg->endpoint_wall_ms = now_ms();
    // A speculative decode of this very window (same audio: no speech since)
    // becomes the FINAL's result, now or when it finishes. The decode job
    // still checks context and language before adopting it.
    if (s.spec_utt == tr.id && s.spec_last_speech_end == is.last_speech_end && !s.spec_seg &&
        w.start_sample == tr.start_sample && // no commit since the speculative decode began
        (s.spec_result || s.spec_inflight)) {
        if (s.spec_result) {
            seg->spec_result = std::move(s.spec_result);
            seg->spec_context = s.spec_context;
            seg->spec_lang_decided = s.spec_lang_decided;
            seg->spec_lang = s.spec_lang;
            s.spec_utt = 0;
            s.spec_context.reset();
        } else {
            seg->ready = false; // completed by the speculative job (decode.cpp publish)
            s.spec_waiting = seg.get();
        }
    } else if (s.spec_utt != 0) {
        s.cancel_spec_locked();
    }
    tr.sealed = true;
    tr.end_sample = w.start_sample + len;
    tr.endpoint_wall_ms = seg->endpoint_wall_ms;
    EventSpec ev;
    ev.kind = VOCARET_EVENT_SPEECH_END;
    ev.utterance_id = tr.id;
    ev.audio_start_ms = static_cast<uint32_t>(tr.start_sample / kSamplesPerMs);
    ev.audio_end_ms = static_cast<uint32_t>(tr.end_sample / kSamplesPerMs);
    is.last_utt_end = tr.end_sample;
    abort_partial_of_window(s, w.wid);
    s.live.reset();
    s.outstanding_finals++;
    is.in_utt = false;
    is.speech_run = 0;
    is.gap_run = 0;
    is.silence_started = false;
    is.silence_run = 0;
    is.pause_cut_done = false;
    if (is.vad) is.vad->reset_utterance();
    is.vad_context_start = is.clock;
    emit(s, std::move(ev), fx);
    queue_segment(s, std::move(seg), fx);
}

// max_utterance_ms reached: commit at the quietest point of the last 3 s.
void forced_commit(Session &s, IngestState &is, Effects &fx) {
    LiveWindow &w = *s.live;
    const size_t n = w.audio.size();
    const size_t search = std::min<size_t>(ms_to_samples(kCutSearchMs), n * 2 / 5);
    size_t cut = quietest_point(w.audio, n - search, n);
    if (cut >= n || cut < n * 3 / 10) cut = n;
    cut_commit(s, is, cut, fx);
}

enum class Step { Consumed, Blocked };

// Applies one frame (m held).
Step apply_frame(Session &s, IngestState &is, const float *x, float p, bool voiced, Effects &fx) {
    const SessionConfig &cfg = s.cfg;
    const uint32_t F = static_cast<uint32_t>(is.frame);
    const float thr = cfg.vad_threshold;
    const float neg_thr = std::max(0.01f, thr - 0.15f);
    const size_t max_len = ms_to_samples(cfg.max_utterance_ms);
    const bool vad_off = cfg.vad_mode == VOCARET_VAD_OFF;

    // Decide first whether this frame needs to queue a segment; if it does
    // and the queue is full, stop without consuming anything.
    if (is.in_utt && s.live) {
        const bool cut = s.live->audio.size() + F > max_len;
        bool endpoint = false;
        if (!vad_off) {
            uint32_t run = is.silence_run;
            bool started = is.silence_started;
            if (p >= thr) {
                run = 0;
                started = false;
            } else {
                if (p < neg_thr) started = true;
                if (started) run += F;
            }
            endpoint = run >= ms_to_samples(cfg.endpoint_silence_ms);
        }
        if ((cut || endpoint) && !can_queue(s, s.live->audio.size())) return Step::Blocked;
        if (cut) forced_commit(s, is, fx);
    }

    const uint64_t fstart = is.clock;
    ring_push(is, x, F);
    is.clock += F;
    s.speech_prob.store(p, std::memory_order_relaxed);

    bool frame_in_window = false; // open_utterance copies the ring, which already holds this frame
    if (!is.in_utt) {
        if (vad_off) {
            open_utterance(s, is, fstart, fx);
            frame_in_window = true;
        } else {
            if (p >= thr) {
                if (is.speech_run == 0) {
                    is.run_start = fstart;
                    is.run_voiced = 0;
                }
                is.speech_run += F;
                if (voiced) is.run_voiced += F;
                is.gap_run = 0;
            } else if (is.speech_run > 0) {
                is.gap_run += F;
                if (is.gap_run > ms_to_samples(kOnsetGapMs)) is.speech_run = is.gap_run = 0;
            }
            if (is.speech_run >= ms_to_samples(cfg.min_speech_ms)) {
                // Silero confirms speech late on the first utterance of a stream
                // and shortly after its state was reset (end of the previous
                // utterance): start where the audio rose. Otherwise it is on time,
                // and the energy VAD has no lag: their onsets are kept as is.
                const uint64_t pre = ms_to_samples(cfg.pre_roll_ms);
                uint64_t start = is.run_start > pre ? is.run_start - pre : 0;
                const bool cold = is.silero && (is.last_utt_end == 0 || is.run_start < is.vad_context_start + ms_to_samples(kColdVadMs));
                // Backends that do not hallucinate on extra leading audio
                // (Parakeet) back-date every onset: never lose the start of an
                // utterance (Silero confirmed "Built by ..." 0.5 s late after a
                // 1.6 s pause, the context decode then gave those words to the
                // previous utterance). Whisper keeps the narrower rule (moved
                // window starts reshuffled its output).
                if (cold || !s.backend->caps().hallucination_prone) {
                    // Only move the start when the audio rose before what the
                    // pre-roll already covers (windows that need no change
                    // keep it: whisper's output is sensitive to the window).
                    const uint64_t onset = backdate_onset(is, is.run_start, is.last_utt_end);
                    // Parakeet keeps a full pre-roll before the onset: with
                    // context carry, its word times in the joint decode run
                    // ~100 ms early, and the first word must stay on this side
                    // of the boundary.
                    const uint64_t margin = s.backend->caps().hallucination_prone ? ms_to_samples(kOnsetMarginMs) : pre;
                    start = std::min(start, onset > margin ? onset - margin : 0);
                    // First utterance with speech right at the stream start:
                    // keep everything from the stream start (push-to-talk
                    // starts speaking right away).
                    if (is.last_utt_end == 0 && onset <= ms_to_samples(kStreamStartMs)) start = 0;
                }
                start = std::max(start, is.last_utt_end);
                const uint32_t run = is.speech_run, run_voiced = is.run_voiced;
                open_utterance(s, is, start, fx, is.run_start, run, run_voiced);
                s.live->tr->speech_samples = run;
                s.live->tr->voiced_samples = run_voiced;
                is.speech_run = is.gap_run = 0;
            }
            return Step::Consumed;
        }
    }

    LiveWindow &w = *s.live;
    UttText &tr = *w.tr;
    if (!frame_in_window) {
        w.audio.insert(w.audio.end(), x, x + F);
        feed_right_context(s, x, F, fx);
    }
    if (frame_in_window) w.marks.clear(); // VAD_OFF open: the window is exactly this frame
    w.marks.push_back({static_cast<uint32_t>(w.audio.size()), uint8_t((p >= thr ? 1 : 0) | (p >= thr && voiced ? 2 : 0))});
    if (p >= thr) {
        // Speech again: a speculative final of the old window is void.
        if (s.spec_utt == tr.id) s.cancel_spec_locked();
        is.last_speech_end = is.clock;
        is.silence_started = false;
        is.silence_run = 0;
        is.pause_cut_done = false;
        w.speech_samples += F;
        tr.speech_samples += F;
        if (voiced) {
            w.voiced_samples += F;
            tr.voiced_samples += F;
        }
    } else {
        if (p < neg_thr) is.silence_started = true;
        if (is.silence_started) is.silence_run += F;
    }
    // Speculative final: the FINAL's window ends kTailMs after the last
    // speech, so once that much silence has passed it is complete and can be
    // decoded while the endpoint is being confirmed. It starts at that
    // earliest point: started later (at half the endpoint time) it rarely
    // beat a normal final. Only for an utterance with no commits (the FINAL
    // is then this one window).
    if (!vad_off && spec_final_enabled() && is.silence_started && s.spec_utt != tr.id &&
        is.silence_run >= ms_to_samples(kTailMs) &&
        is.silence_run < ms_to_samples(cfg.endpoint_silence_ms) && tr.pending.empty() && tr.committed.empty() &&
        !pending_commit(s) && w.start_sample == tr.start_sample && !s.spec_inflight && !s.spec_waiting) {
        const uint64_t end = std::min<uint64_t>(is.last_speech_end + ms_to_samples(kTailMs), is.clock);
        const size_t len = end > w.start_sample ? static_cast<size_t>(end - w.start_sample) : 0;
        s.cancel_spec_locked();
        s.spec_seg = make_final_segment(w, len);
        s.spec_utt = tr.id;
        s.spec_last_speech_end = is.last_speech_end;
        // No more partials of this window: drop a pending request and stop
        // one in flight, so the speculative decode gets the next worker.
        w.partial_wanted = false;
        abort_partial_of_window(s, w.wid);
        fx.sched = true;
    }
    // Mid-sentence pause: when the latest decode of this utterance does not
    // end a sentence, wait longer before ending it (endpoint_open_ms).
    uint32_t need_ms = cfg.endpoint_silence_ms;
    if (cfg.endpoint_open_ms > cfg.endpoint_silence_ms && !vad_off) {
        int open = -1;
        if (s.spec_utt == tr.id && s.spec_open >= 0) {
            open = s.spec_open; // the FINAL's own window, decoded speculatively
        } else if (!w.last_partial_text.empty()) {
            const char c = w.last_partial_text.back();
            open = (c == '.' || c == '?' || c == '!') ? 0 : 1;
        }
        if (open == 1) need_ms = cfg.endpoint_open_ms;
    }
    if (!vad_off && is.silence_run >= ms_to_samples(need_ms)) {
        const uint64_t end = std::min<uint64_t>(is.last_speech_end + ms_to_samples(kTailMs), is.clock);
        const size_t len = end > w.start_sample ? static_cast<size_t>(end - w.start_sample) : 0;
        seal_utterance(s, is, len, fx);
        return Step::Consumed;
    }
    // Pause commit: the phrase before a clear pause goes to the final model
    // while the user keeps speaking.
    if (cfg.commits && !is.pause_cut_done && is.silence_run >= ms_to_samples(cfg.commit_pause_ms) &&
        w.speech_samples >= ms_to_samples(cfg.commit_min_speech_ms) && is.last_speech_end > w.start_sample &&
        can_queue(s, w.audio.size())) {
        const uint64_t cut_abs = is.last_speech_end + (is.clock - is.last_speech_end) / 2;
        cut_commit(s, is, static_cast<size_t>(cut_abs - w.start_sample), fx);
        is.pause_cut_done = true;
    }
    return Step::Consumed;
}

void request_partial(Session &s, Engine &eng, Effects &fx) {
    if (!s.cfg.partials || !s.live) return;
    LiveWindow &w = *s.live;
    // Trailing silence: a partial would only re-read the same speech, and it
    // would hold the worker the speculative final (or the FINAL) needs.
    if (s.spec_utt == w.tr->id) return;
    if (w.audio.size() < ms_to_samples(kMinPartialWindowMs)) return;
    const size_t advanced = w.audio.size() - std::min(w.audio.size(), w.audio_at_request);
    if (advanced < ms_to_samples(kPartialStepMs)) return;
    if (w.speech_samples == 0) return; // nothing spoken in this window yet (e.g. right after a cut)
    if (w.partial_wanted) {
        // Still waiting for a worker: the request coalesces (latest wins).
        if (advanced >= ms_to_samples(s.cfg.partial_interval_ms)) {
            eng.note_partial_skipped();
            w.audio_at_request = w.audio.size();
        }
        return;
    }
    w.partial_wanted = true;
    w.audio_at_request = w.audio.size();
    fx.sched = true;
}

} // namespace

uint32_t utterance_context_ms() {
    static const uint32_t v = [] {
        const char *e = std::getenv("VOCARET_CONTEXT_MS");
        if (!e) return kUtteranceContextMs;
        const long x = std::strtol(e, nullptr, 10);
        return static_cast<uint32_t>(std::min<long>(std::max<long>(x, 0), 10000));
    }();
    return v;
}

uint32_t seam_left_ms() {
    static const uint32_t v = [] {
        const char *e = std::getenv("VOCARET_SEAM_LEFT_MS");
        if (!e) return 0u; // measured: left context makes whisper misplace words at the seam
        const long x = std::strtol(e, nullptr, 10);
        return static_cast<uint32_t>(std::min<long>(std::max<long>(x, 0), 5000));
    }();
    return v;
}

uint32_t seam_context_ms() {
    static const uint32_t v = [] {
        const char *e = std::getenv("VOCARET_SEAM_CONTEXT_MS");
        if (!e) return kSeamContextMs;
        const long x = std::strtol(e, nullptr, 10);
        return static_cast<uint32_t>(std::min<long>(std::max<long>(x, 0), 5000));
    }();
    return v;
}

bool Engine::ingest_round(Session &s, const std::shared_ptr<Session> &sp) {
    if (take_fault(kFaultIngest)) throw std::bad_alloc(); // tests: nothing consumed yet
    IngestState &is = s.ist;
    const SessionConfig &cfg = s.cfg;
    uint64_t epoch;
    {
        std::lock_guard<std::mutex> lk(s.m);
        if (s.closed.load() || s.engine_gone || s.cancelled) return false;
        if (s.event_room() < kIngestReserve) {
            s.waiting_room = true;
            return false;
        }
        epoch = s.epoch;
    }
    if (is.epoch != epoch) reset_ingest(s, is, epoch, *this);

    bool input_left = false;
    uint64_t gap_in = 0;
    // Frames left from a round that was blocked (no event room, segment queue
    // full): this round finishes them and does not look at the input buffer.
    // The same while a flush() point waits for its utterance to be ended:
    // nothing pushed after the point may be read before that.
    const bool resumed = is.frames_consumed < is.frame_probs.size() || is.cut_due;
    if (!resumed) {
        is.frames.clear();
        is.frame_probs.clear();
        is.frame_voiced.clear();
        is.frames_consumed = 0;
        std::vector<float> &raw = is.scratch;
        bool finishing_input = false;
        bool cut = false; // a flush() point is reached: nothing is read this round
        {
            InLock lk(s);
            if (s.in_epoch != epoch) return true; // reset/cancel raced; the next round resyncs
            gap_in = s.in_dropped;
            s.in_dropped = 0;
            // Owed until the OVERRUN event is queued below: a round that
            // returns early (VAD fallback) must not lose the report.
            is.gap_unreported += gap_in;
            size_t max_n = size_t(cfg.input_rate) * kRoundMs / 1000;
            if (!s.in_flushes.empty()) {
                // Read up to the flush point, not across it. `front` is the
                // index of the oldest buffered sample (dropped input moved it).
                const uint64_t front = s.pushed_samples - s.in_q.size();
                const uint64_t at = s.in_flushes.front();
                if (at <= front) {
                    s.in_flushes.pop_front();
                    cut = true;
                    max_n = 0;
                } else {
                    max_n = static_cast<size_t>(std::min<uint64_t>(max_n, at - front));
                }
            }
            raw.resize(std::min(max_n, s.in_q.size()));
            s.in_q.pop(raw.data(), raw.size());
            input_left = s.in_q.size() > 0 || !s.in_flushes.empty();
            finishing_input = s.in_finishing && !input_left && !cut;
        }
        if (gap_in > 0) {
            // Dropped input (DROP_OLDEST) is a discontinuity: finish the
            // pre-gap audio, feed enough silence to end an open utterance,
            // and owe the rest of the timeline as a jump applied between
            // utterances (so utterance times stay exact).
            const uint64_t gap16 = gap_in * kSampleRate / cfg.input_rate;
            is.rs.flush(is.staging);
            // The silence must outlast the longest endpoint wait: mid-sentence
            // the endpointer needs endpoint_open_ms, not endpoint_silence_ms.
            const uint32_t end_ms = std::max(cfg.endpoint_silence_ms, cfg.endpoint_open_ms);
            const uint64_t fill = std::min<uint64_t>(gap16, ms_to_samples(end_ms + 100));
            is.staging.insert(is.staging.end(), static_cast<size_t>(fill), 0.0f);
            is.pending_skip += gap16 - fill;
        }
        is.rs.process(raw.data(), raw.size(), is.staging);
        if (cut || (finishing_input && !is.flushed)) {
            is.rs.flush(is.staging);
            // Pad the last partial frame so no pushed audio is lost.
            const size_t rem = is.staging.size() % size_t(is.frame);
            if (rem) is.staging.insert(is.staging.end(), size_t(is.frame) - rem, 0.0f);
            if (cut) {
                // The stream goes on: what is pushed next is a new start for
                // the resampler (it follows a stop, not this audio).
                is.rs.reset();
                is.cut_due = true;
            } else {
                is.flushed = true;
            }
        }
        // Twice at most: when Silero fails, the same audio is framed again
        // for the energy VAD in this round. It must not wait for the next
        // one: at a flush() point that round only ends the utterance, and
        // the audio before the point would end up after it.
        for (int attempt = 0; attempt < 2; ++attempt) {
            const size_t F = size_t(is.frame);
            const size_t n_frames = is.staging.size() / F;
            if (n_frames == 0) break;
            is.frames.assign(is.staging.begin(), is.staging.begin() + static_cast<std::ptrdiff_t>(n_frames * F));
            is.staging.erase(is.staging.begin(), is.staging.begin() + static_cast<std::ptrdiff_t>(n_frames * F));
            is.frame_probs.resize(n_frames);
            const float *vad_frames = is.frames.data();
            if (is.silero && VadGain::enabled()) {
                // Quiet input raised for Silero only (see VadGain); the energy
                // VAD follows the level itself.
                is.vad_in.resize(is.frames.size());
                is.vad_gain.apply(is.frames.data(), static_cast<int>(n_frames), is.frame, is.vad_in.data());
                vad_frames = is.vad_in.data();
            }
            if (is.vad->process(vad_frames, static_cast<int>(n_frames), is.frame_probs.data())) {
                // Voicing: the energy VAD reports harmonic frames; Silero has no
                // such output and rejects noise itself, so its speech frames count.
                is.frame_voiced.resize(n_frames);
                const uint8_t *v = is.vad->voiced();
                for (size_t i = 0; i < n_frames; ++i)
                    is.frame_voiced[i] = v ? v[i] : uint8_t(is.frame_probs[i] >= cfg.vad_threshold ? 1 : 0);
                break;
            }
            // The VAD failed: put the audio back. From Silero, fall back to
            // the energy VAD for the rest of the session.
            is.staging.insert(is.staging.begin(), is.frames.begin(), is.frames.end());
            is.frames.clear();
            is.frame_probs.clear();
            is.frame_voiced.clear();
            if (!is.silero) return true; // the energy VAD does not fail; try again next round
            is.vad.reset(new EnergyVad());
            is.silero = false;
            is.frame = is.vad->frame_samples();
            is.report_vad_error = true;
            if (is.flushed || is.cut_due) {
                // The padding at the end of the input (or at the flush point)
                // was sized for the old frame; without re-padding, a
                // remainder would stay in `staging`: lost at a flush point,
                // and at the end the session would never report FINISHED.
                const size_t rem = is.staging.size() % size_t(is.frame);
                if (rem) is.staging.insert(is.staging.end(), size_t(is.frame) - rem, 0.0f);
            }
        }
    }

    Effects fx;
    bool blocked = false;
    bool more = false;
    {
        std::lock_guard<std::mutex> lk(s.m);
        if (s.epoch != epoch || s.closed.load() || s.engine_gone) return !s.closed.load() && !s.engine_gone;
        if (is.report_vad_error) {
            is.report_vad_error = false;
            EventSpec ev;
            ev.kind = VOCARET_EVENT_ERROR;
            ev.status = VOCARET_ERR_BACKEND;
            ev.message = "Silero VAD unavailable for this session; continuing with the energy VAD";
            ev.utterance_id = s.last_utt_id;
            emit(s, std::move(ev), fx);
        }
        if (is.gap_unreported > 0) {
            EventSpec ev;
            ev.kind = VOCARET_EVENT_OVERRUN;
            ev.utterance_id = s.last_utt_id;
            ev.dropped_ms = static_cast<uint32_t>(is.gap_unreported * 1000 / cfg.input_rate);
            is.gap_unreported = 0;
            emit(s, std::move(ev), fx);
        }
        const size_t F = size_t(is.frame);
        while (is.frames_consumed < is.frame_probs.size()) {
            if (s.event_room() < kIngestReserve) {
                s.waiting_room = true;
                blocked = true;
                break;
            }
            const size_t i = is.frames_consumed;
            if (apply_frame(s, is, is.frames.data() + i * F, is.frame_probs[i], is.frame_voiced[i] != 0, fx) ==
                Step::Blocked) {
                blocked = true;
                break;
            }
            is.frames_consumed++;
        }
        const bool all_consumed = is.frames_consumed >= is.frame_probs.size();
        if (all_consumed && is.pending_skip > 0) {
            if (!is.in_utt) {
                is.clock += is.pending_skip;
                is.ring.clear();
                is.pending_skip = 0;
            } else if (cfg.vad_mode == VOCARET_VAD_OFF) {
                is.pending_skip = 0; // push-to-talk: the utterance just continues
            }
        }
        // flush(): everything pushed before the call is applied. The
        // utterance in progress ends here, as at an endpoint but without the
        // silence; the session keeps listening.
        if (all_consumed && !blocked && is.cut_due) {
            if (s.event_room() < kIngestReserve) {
                s.waiting_room = true;
                blocked = true;
            } else if (is.in_utt && s.live && !can_queue(s, s.live->audio.size())) {
                blocked = true; // a worker taking a segment starts the next round
            } else {
                if (is.in_utt && s.live) {
                    const LiveWindow &w = *s.live;
                    size_t len = w.audio.size();
                    if (cfg.vad_mode != VOCARET_VAD_OFF && is.silence_started && is.last_speech_end > w.start_sample) {
                        // Trailing silence: the window ends where an endpoint
                        // would end it (and a speculative final of it holds).
                        const uint64_t end = std::min<uint64_t>(is.last_speech_end + ms_to_samples(kTailMs), is.clock);
                        len = std::min(len, static_cast<size_t>(end - w.start_sample));
                    }
                    seal_utterance(s, is, len, fx);
                }
                // An onset that was still being confirmed ends here too: what
                // follows the flush is not its continuation.
                is.speech_run = is.gap_run = 0;
                is.cut_due = false;
                s.flush_waits.push_back(s.finals_done + s.outstanding_finals);
            }
        }
        if (all_consumed && !blocked && is.flushed && s.finishing && !s.ingest_drained && is.staging.empty()) {
            if (is.in_utt && s.live) {
                if (!can_queue(s, s.live->audio.size())) blocked = true;
                else seal_utterance(s, is, s.live->audio.size(), fx);
            }
            if (!blocked) s.ingest_drained = true;
        }
        // FLUSHED: once every FINAL of the audio before the flush is queued
        // (the decode thread counts them and starts a round). FINISHED comes
        // after the last FLUSHED; the decode thread queues it itself when no
        // flush is pending.
        while (!s.flush_waits.empty() && s.flush_waits.front() <= s.finals_done) {
            if (s.event_room() == 0) {
                s.waiting_room = true;
                blocked = true;
                break;
            }
            s.flush_waits.pop_front();
            s.flushes_pending.fetch_sub(1);
            EventSpec ev;
            ev.kind = VOCARET_EVENT_FLUSHED;
            ev.utterance_id = s.last_utt_id;
            emit(s, std::move(ev), fx);
        }
        if (s.finishing && s.ingest_drained && s.outstanding_finals == 0 && s.flush_waits.empty() &&
            s.state != VOCARET_STATE_FINISHED) {
            if (s.event_room() == 0) {
                s.waiting_room = true;
                blocked = true;
            } else {
                EventSpec ev;
                ev.kind = VOCARET_EVENT_FINISHED;
                ev.utterance_id = s.last_utt_id;
                emit(s, std::move(ev), fx);
                s.state = VOCARET_STATE_FINISHED;
            }
        }
        request_partial(s, *this, fx);
        if (!s.segq.empty()) fx.sched = true;
        s.update_state_locked();
        // A resumed round runs again to look at the input buffer. Nothing
        // else would start one when that buffer is full under REJECT (every
        // push is refused, and a refused push kicks nothing) and no decode or
        // event is pending: the session would stop for good.
        more = !blocked && (input_left || resumed || is.frames_consumed < is.frame_probs.size() ||
                            (s.finishing && !s.ingest_drained));
    }
    if (fx.notify) s.fire_notify();
    if (fx.sched) kick_scheduler(sp);
    if (fx.seg_queued) abort_partials_for_segment();
    return more;
}

} // namespace vocaret
