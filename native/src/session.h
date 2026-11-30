// Session: one dictation stream.
//
// Locks (always taken in this order, never the reverse):
//   Engine::sched_m_  ->  Session::m  ->  Session::in_m
// Session::notify_m is taken alone (never while holding another lock), and
// is the only lock held while a host hook runs.
//
//   in_m     input ring + level meter (push_audio touches nothing else)
//   m        events, state machine, utterances, decode bookkeeping
//   ist      ingest-thread-only state (no lock; only the ingest thread, or
//            engine destroy after joining it)
//
// Utterance model (all under m):
//   UttText      one utterance's text: committed phrases (final-model text),
//                provisional phrases cut but not committed yet, language.
//   LiveWindow   the phrase being spoken: audio since the last cut, the
//                agreement state of its partials.
//   SegmentReq   a phrase handed to the final model: a commit (utterance
//                continues) or the final (endpoint). FIFO per session, at most
//                one in flight, so commits complete in order before the final.
//                A commit is "not ready" (not schedulable) until its right
//                seam context has arrived; only the newest one can be.
#pragma once

#include "backend.h"
#include "common.h"
#include "events.h"
#include "level.h"
#include "resampler.h"
#include "stabilizer.h"
#include "text.h"
#include "vad.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vocaret {

class Engine;
struct ModelEntry;

constexpr size_t kMaxQueuedSegments = 4; // queued (not started) commit/final segments per session
constexpr int kMaxPendingFlushes = 16;   // flush() calls not yet answered by FLUSHED, per session
constexpr uint32_t kSeamContextMs = 1000; // audio on each side of a cut that a segment decode also sees
// kSeamContextMs, or VOCARET_SEAM_CONTEXT_MS (diagnostic override, read once).
uint32_t seam_context_ms();
uint32_t seam_left_ms(); // left context: 0 unless VOCARET_SEAM_LEFT_MS (diagnostic)
// Audio of the previous utterance given as left context to the next one's
// commit/final decodes, for backends with BackendCaps::audio_context
// (VOCARET_CONTEXT_MS overrides it for measurements; 0 = off).
uint32_t utterance_context_ms();
// Speculative finals (VOCARET_SPEC_FINAL=0 turns them off for measurements).
bool spec_final_enabled();

struct SessionConfig {
    uint32_t input_rate = 16000;
    std::string model_id;
    std::string partial_model_id; // == model_id when not set
    std::vector<std::string> languages{"en"};
    std::string initial_language = "en";
    bool partials = true;
    uint32_t partial_interval_ms = 300;
    uint32_t endpoint_silence_ms = 650;
    uint32_t min_speech_ms = 160;
    uint32_t pre_roll_ms = 240;
    uint32_t max_utterance_ms = 24000;
    int vad_mode = VOCARET_VAD_AUTO; // resolved: ENERGY, SILERO or OFF
    float vad_threshold = 0.5f;
    int quality = VOCARET_QUALITY_BALANCED;
    bool word_details = false;
    bool suppress_hallucinations = true;
    uint32_t max_buffered_audio_ms = 30000;
    int overrun_policy = VOCARET_OVERRUN_REJECT;
    uint32_t max_queued_events = 64;
    bool commits = true;               // pause commits enabled
    uint32_t commit_pause_ms = 300;
    uint32_t commit_min_speech_ms = 2000;
    uint32_t cleanup = VOCARET_CLEANUP_DEFAULT; // kClean* bits (cleanup.h); 0 = off
    uint32_t endpoint_open_ms = 1000;  // endpoint while the text is mid-sentence (= endpoint_silence_ms: off)
};

// Fixed-capacity FIFO of float samples.
class SampleRing {
public:
    void init(size_t capacity) {
        buf_.assign(capacity, 0.0f);
        head_ = size_ = 0;
    }
    size_t capacity() const { return buf_.size(); }
    size_t size() const { return size_; }
    size_t free_space() const { return buf_.size() - size_; }
    void clear() { head_ = size_ = 0; }
    void push(const float *x, size_t n);  // n <= free_space()
    void drop_front(size_t n);
    size_t pop(float *out, size_t n);

private:
    std::vector<float> buf_;
    size_t head_ = 0;
    size_t size_ = 0;
};

struct UttText {
    uint32_t id = 0;
    uint64_t start_sample = 0;     // session clock (16 kHz)
    std::vector<Word> committed;   // utterance-relative times
    struct Pending {
        uint32_t seq = 0;
        std::vector<Word> words;   // provisional text of a phrase awaiting its commit decode
        size_t n_promised = 0;     // leading words that may already have been shown as settled
    };
    std::deque<Pending> pending;
    uint32_t next_seq = 1;
    bool lang_decided = false;
    bool lang_from_text = false;   // backend cannot identify/select the language: estimated from the text
    // Context carry: how the previous utterance ends according to this one's
    // context decode (see decode.cpp).
    bool ctx_join_known = false;
    bool ctx_sentence_end = false;
    std::string ctx_last_punct;
    std::string lang;
    float lang_conf = 0;
    std::string runner_lang;
    float runner_p = 0;
    uint64_t speech_samples = 0;   // whole utterance
    uint64_t voiced_samples = 0;
    double decode_ms = 0;          // final-model decode time so far
    double endpoint_wall_ms = 0;
    uint64_t end_sample = 0;
    bool sealed = false;
};

struct LiveWindow {
    std::shared_ptr<UttText> tr;
    uint64_t wid = 0;              // window id (a cut starts a new window)
    uint64_t start_sample = 0;     // session clock of the window start
    std::vector<float> audio;
    std::vector<float> left;       // audio just before start_sample (seam context for segment decodes)
    uint64_t speech_samples = 0;   // within this window
    uint64_t voiced_samples = 0;
    // Per VAD frame: window-relative end sample and speech/voiced flags, so a
    // cut can split the speech statistics between the phrase and the rest.
    struct FrameMark {
        uint32_t end;
        uint8_t flags; // 1 = speech, 2 = voiced
    };
    std::vector<FrameMark> marks;
    bool voicing_known = true;     // false with Silero (no spectral voicing; it rejects noise itself)
    StabState stab;                // stable + tail of this window
    bool partial_wanted = false;
    size_t audio_at_request = 0;
    std::string last_partial_text;
    uint32_t last_partial_stable = 0;
};

enum class JobKind { Partial, Commit, Final };

struct JobResult; // decode.cpp

struct SegmentReq {
    bool final = false;
    std::shared_ptr<UttText> tr;
    uint64_t start_sample = 0;     // session clock of audio[0]
    std::vector<float> audio;      // left context + the phrase (core) + right context
    // The phrase itself, session clock: [core_from, core_to). Audio outside it
    // is context for the decoder; words starting at or after core_to belong
    // to the next phrase (its audio starts there) and are dropped.
    uint64_t core_from = 0;
    uint64_t core_to = UINT64_MAX;
    bool ready = true;             // false while a commit still collects right context
    size_t right_need = 0;         // samples of right context still to append
    uint32_t first_seq = 0, last_seq = 0; // UttText::pending entries covered (0 = none)
    uint64_t speech_samples = 0;
    uint64_t voiced_samples = 0;
    bool voicing_known = true;
    std::vector<Word> promised;    // words that must be kept verbatim at the start
    // Speculative final: the result of a decode of exactly this segment that
    // ran while the endpoint silence was still being confirmed, with the
    // inputs it used; adopted only if the real job gets the same ones.
    std::shared_ptr<JobResult> spec_result;
    std::shared_ptr<const ContextSnapshot> spec_context;
    bool spec_lang_decided = false;
    std::string spec_lang;
    double endpoint_wall_ms = 0;
};

struct Job {
    Job() { live_counters().jobs++; }
    ~Job() { live_counters().jobs--; }
    Job(const Job &) = delete;
    Job &operator=(const Job &) = delete;

    JobKind kind = JobKind::Partial;
    std::shared_ptr<class Session> session;
    // Tail partial (decode.cpp): the window starts after the beginning of the
    // live window; stable words ending by this utterance-relative time are
    // kept and the decode supplies the words after it. -1 = whole window.
    int32_t tail_keep_ms = -1;
    std::shared_ptr<BackendModel> model;
    std::shared_ptr<UttText> tr;
    uint64_t epoch = 0;
    uint32_t utt_id = 0;
    uint64_t wid = 0;                     // PARTIAL: live window id
    bool speculative = false;             // FINAL decoded before the endpoint is confirmed (no events)
    uint64_t spec_id = 0;
    std::unique_ptr<SegmentReq> seg;      // COMMIT / FINAL
    std::vector<float> window;            // PARTIAL: copy of the window
    int32_t window_offset_ms = 0;         // window start within the utterance (< 0: left context)
    uint64_t speech_ms = 0;               // speech in this window
    uint64_t voiced_ms = 0;
    uint64_t utt_speech_ms = 0;           // speech in the utterance so far
    bool voicing_known = true;
    std::string prompt_text;              // earlier text of this utterance
    std::shared_ptr<const ContextSnapshot> context;
    bool lang_decided = false;
    std::string lang;                     // decided language, or the prior
    float lang_conf = 0;
    std::string runner_lang;
    float runner_p = 0;
    size_t reserved = 0;
    std::atomic<bool> abort{false};
    double started_ms = 0;
    // Preallocated so a failing publish can still terminate the utterance.
    EventPtr spare_error, spare_final, spare_finished;
    // Publish progress, so a publish that throws half-way is finished exactly once.
    bool reserve_released = false;
    bool text_applied = false; // COMMIT: words moved into the utterance; FINAL: FINAL queued
};

struct IngestState {
    uint64_t epoch = UINT64_MAX;
    Resampler rs;
    std::unique_ptr<Vad> vad;
    bool silero = false;
    std::vector<float> staging;       // 16 kHz samples not yet framed
    std::vector<float> frames;        // framed samples awaiting the endpointer
    std::vector<float> frame_probs;   // one per pending frame
    VadGain vad_gain;                 // level for Silero (the frames themselves are not changed)
    std::vector<float> vad_in;        // `frames` at that level
    std::vector<uint8_t> frame_voiced;
    size_t frames_consumed = 0;       // pending frames already applied
    int frame = 320;
    uint64_t clock = 0;               // 16 kHz samples applied (session clock)
    bool flushed = false;             // resampler flushed after finish()
    // A flush() point was reached: once the frames up to it are applied, the
    // utterance in progress ends there. Until then no later input is read.
    bool cut_due = false;
    std::vector<float> ring;          // recent audio for pre-roll
    size_t ring_cap = 0;
    // Endpointer.
    bool in_utt = false;
    uint64_t run_start = 0;
    uint32_t speech_run = 0;
    uint32_t run_voiced = 0;
    uint32_t gap_run = 0;
    bool silence_started = false;
    uint32_t silence_run = 0;
    uint64_t last_speech_end = 0;
    uint64_t last_utt_end = 0;
    bool pause_cut_done = false;      // this pause already produced a commit
    uint64_t pending_skip = 0;        // timeline jump owed after a DROP_OLDEST gap
    uint64_t gap_unreported = 0;      // dropped input samples whose OVERRUN event is not queued yet
    uint64_t vad_context_start = 0;   // clock when the VAD state was last reset (stream start, utterance end)
    bool report_vad_error = false;
    std::vector<float> scratch;
};

class Session : public std::enable_shared_from_this<Session> {
public:
    Session(std::shared_ptr<Engine> engine, SessionConfig cfg, std::vector<std::shared_ptr<ModelEntry>> entries,
            std::shared_ptr<BackendModel> backend, std::shared_ptr<BackendModel> partial_backend);
    ~Session();

    // ---- public operations (called from c_api) ----
    vocaret_status push(const float *samples, size_t n, const int16_t *samples_i16);
    vocaret_status finish();
    vocaret_status flush();
    vocaret_status reset();
    vocaret_status cancel();
    vocaret_status set_context(std::shared_ptr<const ContextSnapshot> ctx);
    vocaret_status poll(uint32_t timeout_ms, vocaret_event **out);
    vocaret_status set_notify(vocaret_notify_fn fn, void *user);
    vocaret_status get_level(vocaret_level *out);
    void close();
    void wake();

    // ---- engine side ----
    // Engine destroy: wake pollers, call the hook once, drop backend objects.
    void on_engine_shutdown();
    void release_ingest_resources();

    const SessionConfig cfg;
    const std::shared_ptr<Engine> engine;
    const std::vector<std::shared_ptr<ModelEntry>> model_entries; // distinct entries referenced
    const std::shared_ptr<BackendModel> backend;         // commits + finals
    const std::shared_ptr<BackendModel> partial_backend; // partials (may equal backend)
    const bool agreement_stability;                      // partials come from the final model
    const uint64_t accounted_bytes;

    // ---- input side (in_m) ----
    std::mutex in_m;
    std::atomic<int> in_waiters{0};   // threads waiting for in_m (push_audio yields to them)
    SampleRing in_q;
    size_t in_reserved = 0;           // space promised to pushes in progress (REJECT all-or-nothing)
    bool accepting = true;
    bool in_finishing = false;
    uint64_t in_epoch = 0;
    uint64_t in_dropped = 0;          // input samples dropped (DROP_OLDEST), not yet reported
    uint64_t pushed_samples = 0;      // accepted this generation
    // flush() points, oldest first: the value of pushed_samples when each call
    // was made (the ingest thread reads up to it, then ends the utterance).
    std::deque<uint64_t> in_flushes;
    std::atomic<int> flushes_pending{0}; // flush() calls whose FLUSHED is not queued yet
    LevelMeter meter;
    std::vector<float> conv;          // conversion buffer, one slice (bounded)
    LevelSnapshot level;
    std::atomic<int> state_pub{VOCARET_STATE_LISTENING};
    std::atomic<float> speech_prob{0};
    std::atomic<int64_t> last_push_ms{0}; // steady-clock ms of the last push (level decay)
    std::atomic<uint64_t> audio_ms_pub{0};

    // ---- main (m) ----
    std::mutex m;
    std::condition_variable cv;
    uint64_t epoch = 0;
    uint32_t generation = 0;
    uint64_t next_seq = 1;
    int state = VOCARET_STATE_LISTENING;
    bool finishing = false;
    bool cancelled = false;
    bool ingest_drained = false;
    bool engine_gone = false;
    std::deque<EventPtr> events;
    size_t reserved = 0;
    std::unique_ptr<LiveWindow> live;
    uint64_t next_wid = 1;
    std::deque<std::unique_ptr<SegmentReq>> segq;
    std::shared_ptr<Job> seg_inflight;
    std::shared_ptr<Job> part_inflight;
    uint32_t outstanding_finals = 0;
    // flush(): FINALs published this generation, and for each flush point the
    // ingest thread has passed, the count that must be reached before its
    // FLUSHED is queued (the utterances sealed before the point). In order.
    uint64_t finals_done = 0;
    std::deque<uint64_t> flush_waits;
    uint32_t next_utt_id = 1;
    uint32_t last_utt_id = 0;
    std::string last_lang;
    // Running transcript of the generation (FINAL texts joined; see
    // vocaret_event.transcript). final_close_pos: offset of the last FINAL's
    // closing punctuation in it (npos if none), the only part that may change.
    std::string transcript;
    size_t final_close_pos = std::string::npos;
    // Start of the last FINAL in `transcript` (before its separator; npos if
    // none), its kept words on the session clock and where its audio ended:
    // a FINAL that opens with a correction cue ("No wait, Postgres.") may
    // rewrite it (VOCARET_JOIN_REPLACE).
    size_t final_start_pos = std::string::npos;
    std::vector<Word> final_words;
    uint64_t final_end_sample = 0;
    // Speculative final (ingest.cpp / decode.cpp): spec_seg waits for a
    // worker, spec_inflight runs, spec_result holds a finished decode until
    // the endpoint is confirmed; spec_waiting is the sealed FINAL segment
    // waiting for spec_inflight. Everything is dropped when speech resumes,
    // on reset/cancel, or if any input of the final decode differs.
    std::unique_ptr<SegmentReq> spec_seg;
    std::shared_ptr<Job> spec_inflight;
    std::shared_ptr<JobResult> spec_result;
    std::shared_ptr<const ContextSnapshot> spec_context;
    bool spec_lang_decided = false;
    std::string spec_lang;
    uint64_t spec_id = 0;
    uint32_t spec_utt = 0;
    int spec_open = -1;               // finished speculative decode: 1 no sentence end, 0 sentence end, -1 unknown
    uint64_t spec_last_speech_end = 0;
    SegmentReq *spec_waiting = nullptr;
    void cancel_spec_locked();
    std::shared_ptr<const ContextSnapshot> context;
    double last_partial_start_ms = 0;
    double partial_ema_ms = 0;
    bool waiting_room = false;

    // Helpers (m held).
    size_t event_room() const;
    // Returns true if the queue went from empty to non-empty.
    bool enqueue(EventSpec spec);
    bool enqueue_ready(EventPtr ev); // preallocated event: assigns sequence/generation
    void update_state_locked();
    void discard_events_locked();
    void clear_work_locked();        // drop live window, queued segments, abort in-flight jobs

    // ---- ingest-thread only ----
    IngestState ist;
    std::atomic<bool> ingest_queued{false};

    // ---- scheduler (Engine::sched_m_) ----
    bool in_runq = false;

    // ---- notify (notify_m alone) ----
    void fire_notify();
    std::mutex notify_m;
    vocaret_notify_fn notify_fn = nullptr;
    void *notify_user = nullptr;
    std::atomic<std::thread::id> hook_thread{std::thread::id()};

    std::atomic<bool> closed{false};
    std::atomic<bool> woken{false}; // vocaret_session_wake: every poll returns CANCELLED from now on

private:
    void set_hook_locked_or_inline(vocaret_notify_fn fn, void *user);
};

// Takes Session::in_m with priority over push_audio's slice loop: std::mutex
// is not fair, and a large push re-locking it back to back could otherwise
// starve reset/cancel/close (which hold the session mutex meanwhile) or the
// ingest thread.
class InLock {
public:
    explicit InLock(Session &s) : s_(s) {
        s_.in_waiters.fetch_add(1, std::memory_order_acq_rel);
        s_.in_m.lock();
        s_.in_waiters.fetch_sub(1, std::memory_order_acq_rel);
    }
    ~InLock() { s_.in_m.unlock(); }
    InLock(const InLock &) = delete;
    InLock &operator=(const InLock &) = delete;

private:
    Session &s_;
};

uint64_t estimate_session_bytes(const SessionConfig &cfg, bool silero);

} // namespace vocaret
