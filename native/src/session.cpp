#include "session.h"

#include "engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace vocaret {

namespace {
constexpr double kLevelGraceMs = 100.0; // get_level: no push for this long -> the reading decays
constexpr double kLevelDecayMs = 100.0;
constexpr uint32_t kPushSliceMs = 100; // push_audio works in slices of this much input
} // namespace

// ------------------------------------------------------------ SampleRing ---

void SampleRing::push(const float *x, size_t n) {
    if (n == 0) return; // x may be null; memcpy(…, nullptr, 0) is UB
    const size_t cap = buf_.size();
    size_t tail = (head_ + size_) % cap;
    size_t first = std::min(n, cap - tail);
    std::memcpy(buf_.data() + tail, x, first * sizeof(float));
    if (n > first) std::memcpy(buf_.data(), x + first, (n - first) * sizeof(float));
    size_ += n;
}

void SampleRing::drop_front(size_t n) {
    n = std::min(n, size_);
    head_ = (head_ + n) % std::max<size_t>(1, buf_.size());
    size_ -= n;
}

size_t SampleRing::pop(float *out, size_t n) {
    n = std::min(n, size_);
    if (n == 0) return 0; // out may be null (empty vector)
    const size_t cap = buf_.size();
    size_t first = std::min(n, cap - head_);
    std::memcpy(out, buf_.data() + head_, first * sizeof(float));
    if (n > first) std::memcpy(out + first, buf_.data(), (n - first) * sizeof(float));
    drop_front(n);
    return n;
}

// --------------------------------------------------------------- Session ---

uint64_t estimate_session_bytes(const SessionConfig &cfg, bool silero) {
    // Phrase buffers: a phrase plus seam context on both sides.
    const uint64_t window = uint64_t(cfg.max_utterance_ms + 2 * seam_context_ms()) * kSamplesPerMs * sizeof(float);
    uint64_t b = 0;
    b += uint64_t(cfg.max_buffered_audio_ms) * cfg.input_rate / 1000 * sizeof(float);   // input ring
    b += uint64_t(cfg.input_rate) * kPushSliceMs / 1000 * sizeof(float);                 // conversion slice
    b += window * (kMaxQueuedSegments + 3);   // live window + queued segments + 2 in-flight copies
    b += uint64_t(cfg.input_rate) / 5 * sizeof(float) * 4;                               // staging/resampler
    b += uint64_t(cfg.max_queued_events) * 1024;                                         // events
    b += uint64_t(cfg.pre_roll_ms + cfg.min_speech_ms + 200) * kSamplesPerMs * sizeof(float);
    b += silero ? (3u << 20) : (64u << 10);                                               // VAD
    b += 64u << 10;                                                                       // bookkeeping
    return b;
}

Session::Session(std::shared_ptr<Engine> eng, SessionConfig c, std::vector<std::shared_ptr<ModelEntry>> entries,
                 std::shared_ptr<BackendModel> be, std::shared_ptr<BackendModel> pbe)
    : cfg(std::move(c)), engine(std::move(eng)), model_entries(std::move(entries)), backend(std::move(be)),
      partial_backend(pbe ? std::move(pbe) : backend), agreement_stability(partial_backend == backend),
      accounted_bytes(estimate_session_bytes(cfg, cfg.vad_mode == VOCARET_VAD_SILERO)) {
    live_counters().sessions++;
    in_q.init(std::max<size_t>(1, size_t(uint64_t(cfg.max_buffered_audio_ms) * cfg.input_rate / 1000)));
    meter.configure(static_cast<int>(cfg.input_rate));
    conv.resize(std::max<size_t>(1, size_t(cfg.input_rate) * kPushSliceMs / 1000));
    last_lang = cfg.initial_language;
}

Session::~Session() { live_counters().sessions--; }

size_t Session::event_room() const {
    const size_t used = events.size() + reserved;
    return used >= cfg.max_queued_events ? 0 : cfg.max_queued_events - used;
}

bool Session::enqueue(EventSpec spec) {
    const bool was_empty = events.empty();
    for (auto it = events.begin(); it != events.end(); ++it) {
        const int k = (*it)->kind;
        bool drop = false;
        if ((spec.kind == VOCARET_EVENT_OVERRUN || spec.kind == VOCARET_EVENT_ERROR) && k == spec.kind) {
            // Coalesce: the old undelivered one goes away and the merged event
            // is appended with a fresh sequence, so it never overtakes events
            // queued after it (e.g. the SPEECH_START it refers to).
            if (spec.kind == VOCARET_EVENT_OVERRUN) spec.dropped_ms += (*it)->dropped_ms;
            drop = true;
        } else if (k == VOCARET_EVENT_PARTIAL &&
                   (spec.kind == VOCARET_EVENT_PARTIAL ||
                    (spec.kind == VOCARET_EVENT_FINAL && (*it)->utterance_id == spec.utterance_id))) {
            // At most one undelivered PARTIAL; a FINAL supersedes its utterance's partial.
            drop = true;
        }
        if (drop) {
            events.erase(it);
            break;
        }
    }
    events.emplace_back(make_event(spec, next_seq++, generation));
    cv.notify_all();
    return was_empty;
}

bool Session::enqueue_ready(EventPtr ev) {
    const bool was_empty = events.empty();
    ev->sequence = next_seq++;
    ev->generation = generation;
    events.push_back(std::move(ev));
    cv.notify_all();
    return was_empty;
}

void Session::discard_events_locked() { events.clear(); }

void Session::cancel_spec_locked() {
    if (spec_inflight) spec_inflight->abort.store(true);
    spec_inflight.reset();
    spec_seg.reset();
    spec_result.reset();
    spec_context.reset();
    spec_utt = 0;
    spec_open = -1;
    ++spec_id;
    if (spec_waiting) {
        spec_waiting->ready = true; // decode it the normal way
        spec_waiting = nullptr;
    }
}

void Session::clear_work_locked() {
    if (seg_inflight) seg_inflight->abort.store(true);
    if (part_inflight) part_inflight->abort.store(true);
    spec_waiting = nullptr; // the queue is cleared below
    cancel_spec_locked();
    live.reset();
    segq.clear();
    outstanding_finals = 0;
    finals_done = 0;
    flush_waits.clear(); // reset/cancel discard pending flushes with everything else
    reserved = 0;
}

void Session::update_state_locked() {
    int st;
    if (cancelled) st = VOCARET_STATE_CANCELLED;
    else if (state == VOCARET_STATE_FINISHED) st = VOCARET_STATE_FINISHED;
    else if (finishing) st = VOCARET_STATE_FINALIZING;
    else if (live) st = VOCARET_STATE_SPEECH;
    else if (outstanding_finals > 0) st = VOCARET_STATE_FINALIZING;
    else st = VOCARET_STATE_LISTENING;
    state = st;
    state_pub.store(st, std::memory_order_release);
}

void Session::fire_notify() {
    std::lock_guard<std::mutex> lk(notify_m);
    if (notify_fn && !closed.load()) {
        // Recorded so the hook may remove itself or close its session
        // without waiting on notify_m, which this frame holds.
        hook_thread.store(std::this_thread::get_id());
        notify_fn(notify_user);
        hook_thread.store(std::thread::id());
    }
}

void Session::set_hook_locked_or_inline(vocaret_notify_fn fn, void *user) {
    if (hook_thread.load() == std::this_thread::get_id()) {
        // Called from inside our own hook: this thread already holds notify_m
        // (fire_notify's frame); the running invocation is the last one.
        notify_fn = fn;
        notify_user = user;
        return;
    }
    // Taking notify_m waits for a hook running on another thread; after this
    // the old hook can never be invoked again (fire_notify reads it under
    // notify_m).
    std::lock_guard<std::mutex> lk(notify_m);
    notify_fn = fn;
    notify_user = user;
}

vocaret_status Session::push(const float *samples, size_t n, const int16_t *samples_i16) {
    if (engine->is_shutdown()) return VOCARET_ERR_SHUTDOWN;
    if (n == 0) {
        // State first: a zero-length push after finish/cancel is still a push.
        std::lock_guard<std::mutex> lk(in_m);
        return accepting ? VOCARET_OK : VOCARET_ERR_INVALID_STATE;
    }
    const bool reject = cfg.overrun_policy == VOCARET_OVERRUN_REJECT;
    uint64_t my_epoch;
    size_t pos = 0;
    {
        std::lock_guard<std::mutex> lk(in_m);
        if (!accepting) return VOCARET_ERR_INVALID_STATE;
        my_epoch = in_epoch;
        const size_t cap = in_q.capacity();
        if (reject) {
            const size_t avail = in_q.free_space() > in_reserved ? in_q.free_space() - in_reserved : 0;
            if (n > avail) return VOCARET_ERR_OVERRUN; // all-or-nothing
            in_reserved += n;
        } else if (n > cap) {
            // DROP_OLDEST: only the newest `cap` samples of this chunk can
            // survive, and nothing that is buffered now. Drop the buffer
            // here, not slice by slice: the ingest thread derives the index
            // of the oldest buffered sample from `pushed_samples`, and must
            // not see it moved past samples that are still queued.
            in_dropped += in_q.size() + (n - cap);
            in_q.clear();
            pushed_samples += n - cap;
            pos = n - cap;
        }
    }
    // Bounded slices so in_m is never held for long (reset/cancel/close take
    // it while holding the session mutex).
    const size_t slice = conv.size();
    bool first = true;
    while (pos < n) {
        const size_t k = std::min(slice, n - pos);
        if (!first)
            while (in_waiters.load(std::memory_order_acquire) > 0) std::this_thread::yield(); // let them in first
        first = false;
        std::lock_guard<std::mutex> lk(in_m);
        if (in_epoch != my_epoch) return VOCARET_OK; // reset raced: the rest belongs to the old generation
        if (!accepting) {
            if (reject) in_reserved -= std::min(in_reserved, n - pos);
            return VOCARET_ERR_INVALID_STATE;
        }
        if (samples_i16) {
            for (size_t i = 0; i < k; ++i) conv[i] = float(samples_i16[pos + i]) * (1.0f / 32768.0f);
        } else {
            for (size_t i = 0; i < k; ++i) {
                float v = samples[pos + i];
                if (!(v == v) || std::isinf(v)) v = 0.0f; // NaN/Inf
                conv[i] = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
            }
        }
        if (reject) {
            in_reserved -= std::min(in_reserved, k);
        } else if (k > in_q.free_space()) {
            const size_t need = k - in_q.free_space();
            in_q.drop_front(need);
            in_dropped += need;
        }
        in_q.push(conv.data(), k);
        meter.process(conv.data(), k);
        level.publish(meter);
        last_push_ms.store(static_cast<int64_t>(now_ms()), std::memory_order_relaxed);
        pushed_samples += k;
        audio_ms_pub.store(pushed_samples * 1000 / cfg.input_rate, std::memory_order_relaxed);
        pos += k;
    }
    engine->kick_ingest(shared_from_this());
    return VOCARET_OK;
}

vocaret_status Session::finish() {
    if (engine->is_shutdown()) return VOCARET_ERR_SHUTDOWN;
    {
        std::lock_guard<std::mutex> lk(m);
        if (cancelled || finishing || state == VOCARET_STATE_FINISHED) return VOCARET_ERR_INVALID_STATE;
        finishing = true;
        finish_wall_ms = now_ms();
        speech_prob.store(0);
        {
            InLock lk2(*this);
            accepting = false;
            in_finishing = true;
            // No more audio: the meter shows silence. Cleared under in_m, after
            // `accepting` is off, so a push slice cannot publish concurrently
            // (the level seqlock has one writer at a time).
            level.clear();
        }
        update_state_locked();
    }
    engine->kick_ingest(shared_from_this());
    return VOCARET_OK;
}

// Marks a point in the input: everything pushed so far. The ingest thread
// reads up to it, ends the utterance in progress there and later queues
// FLUSHED (ingest.cpp). Only the input lock is taken: never waits on a decode.
vocaret_status Session::flush() {
    if (engine->is_shutdown()) return VOCARET_ERR_SHUTDOWN;
    {
        InLock lk(*this);
        if (!accepting) return VOCARET_ERR_INVALID_STATE;
        if (flushes_pending.load() >= kMaxPendingFlushes) return VOCARET_ERR_OVERRUN;
        flushes_pending.fetch_add(1);
        in_flushes.push_back(pushed_samples);
    }
    engine->kick_ingest(shared_from_this());
    return VOCARET_OK;
}

vocaret_status Session::reset() {
    if (engine->is_shutdown()) return VOCARET_ERR_SHUTDOWN;
    {
        std::lock_guard<std::mutex> lk(m);
        ++epoch;
        ++generation;
        clear_work_locked();
        discard_events_locked();
        next_utt_id = 1;
        last_utt_id = 0;
        last_lang = cfg.initial_language;
        transcript.clear();
        final_close_pos = std::string::npos;
        final_start_pos = std::string::npos;
        final_words.clear();
        final_end_sample = 0;
        finishing = cancelled = ingest_drained = false;
        waiting_room = false;
        state = VOCARET_STATE_LISTENING;
        last_partial_start_ms = 0;
        {
            InLock lk2(*this);
            in_q.clear();
            in_reserved = 0;
            in_dropped = 0;
            in_flushes.clear();
            flushes_pending.store(0);
            accepting = true;
            in_finishing = false;
            in_epoch = epoch;
            pushed_samples = 0;
            audio_ms_pub.store(0);
            meter.reset();
            level.clear();
        }
        speech_prob.store(0);
        update_state_locked();
    }
    engine->kick_ingest(shared_from_this());
    return VOCARET_OK;
}

vocaret_status Session::cancel() {
    if (engine->is_shutdown()) return VOCARET_ERR_SHUTDOWN;
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(m);
        if (cancelled) return VOCARET_OK;
        ++epoch;
        clear_work_locked();
        discard_events_locked();
        finishing = false;
        ingest_drained = false;
        cancelled = true;
        {
            InLock lk2(*this);
            in_q.clear();
            in_reserved = 0;
            in_dropped = 0;
            in_flushes.clear();
            flushes_pending.store(0);
            accepting = false;
            in_finishing = false;
            in_epoch = epoch;
            level.clear(); // under in_m, like reset() and finish()
        }
        speech_prob.store(0);
        EventSpec ev;
        ev.kind = VOCARET_EVENT_CANCELLED;
        ev.utterance_id = last_utt_id;
        notify = enqueue(std::move(ev));
        update_state_locked();
    }
    if (notify) fire_notify();
    return VOCARET_OK;
}

vocaret_status Session::set_context(std::shared_ptr<const ContextSnapshot> ctx) {
    if (engine->is_shutdown()) return VOCARET_ERR_SHUTDOWN;
    std::lock_guard<std::mutex> lk(m);
    context = std::move(ctx);
    return VOCARET_OK;
}

vocaret_status Session::poll(uint32_t timeout_ms, vocaret_event **out) {
    *out = nullptr;
    std::unique_lock<std::mutex> lk(m);
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        if (closed.load() || woken.load()) return VOCARET_ERR_CANCELLED; // woken, or closed while we waited
        if (!events.empty()) {
            // Delivered even after engine destroy: finals already decoded stay reachable.
            vocaret_event *ev = events.front().release();
            events.pop_front();
            const bool kick = waiting_room && !engine_gone;
            waiting_room = false;
            lk.unlock();
            if (kick) {
                auto self = shared_from_this();
                engine->kick_ingest(self);
                engine->kick_scheduler(self);
            }
            *out = ev;
            return VOCARET_OK;
        }
        if (engine_gone) return VOCARET_ERR_SHUTDOWN;
        if (timeout_ms == 0) return VOCARET_OK;
        live_counters().parked_polls++;
        bool timed_out = false;
        if (timeout_ms == VOCARET_WAIT_FOREVER) cv.wait(lk);
        else timed_out = cv.wait_until(lk, deadline) == std::cv_status::timeout;
        live_counters().parked_polls--;
        if (timed_out) {
            if (closed.load() || woken.load()) return VOCARET_ERR_CANCELLED;
            if (events.empty()) return engine_gone ? VOCARET_ERR_SHUTDOWN : VOCARET_OK;
        }
    }
}

vocaret_status Session::set_notify(vocaret_notify_fn fn, void *user) {
    set_hook_locked_or_inline(fn, user);
    bool gone;
    bool queued;
    {
        std::lock_guard<std::mutex> lk(m);
        gone = engine_gone;
        queued = !events.empty();
    }
    if (fn && (queued || gone) && hook_thread.load() != std::this_thread::get_id()) fire_notify();
    return gone ? VOCARET_ERR_SHUTDOWN : VOCARET_OK;
}

vocaret_status Session::get_level(vocaret_level *out) {
    vocaret_level lv;
    std::memset(&lv, 0, sizeof(lv));
    lv.struct_size = sizeof(lv);
    lv.state = state_pub.load(std::memory_order_acquire);
    level.read(&lv.rms, &lv.peak, lv.bands);
    lv.speech_prob = speech_prob.load(std::memory_order_relaxed);
    // No audio coming in: the reading decays to silence by wall-clock time
    // (100 ms grace, then e^(-t/100 ms)); the stored state is not touched.
    const int64_t last = last_push_ms.load(std::memory_order_relaxed);
    const double idle = last > 0 ? now_ms() - double(last) : 1e9;
    if (idle > kLevelGraceMs) {
        const float k = static_cast<float>(std::exp(-(idle - kLevelGraceMs) / kLevelDecayMs));
        const float f = k < 1e-3f ? 0.0f : k;
        lv.rms *= f;
        lv.peak *= f;
        lv.speech_prob *= f;
        for (float &b : lv.bands) b *= f;
    }
    lv.audio_ms = audio_ms_pub.load(std::memory_order_relaxed);
    if (!write_versioned(out, lv)) return VOCARET_ERR_INVALID_ARGUMENT;
    return engine->is_shutdown() ? VOCARET_ERR_SHUTDOWN : VOCARET_OK;
}

void Session::wake() {
    if (woken.exchange(true)) return; // sticky; the hook fires once
    {
        std::lock_guard<std::mutex> lk(m);
        cv.notify_all();
    }
    // From inside the hook itself the host is awake already (and this thread
    // holds notify_m).
    if (hook_thread.load() != std::this_thread::get_id()) fire_notify();
}

void Session::close() {
    closed.store(true);
    set_hook_locked_or_inline(nullptr, nullptr);
    {
        std::lock_guard<std::mutex> lk(m);
        ++epoch;
        clear_work_locked();
        discard_events_locked();
        cv.notify_all(); // a poll parked on another thread returns CANCELLED
        InLock lk2(*this);
        accepting = false;
        in_q.clear();
        in_reserved = 0;
        in_epoch = epoch;
    }
    engine->session_closed(*this);
}

void Session::on_engine_shutdown() {
    {
        std::lock_guard<std::mutex> lk(m);
        engine_gone = true;
        clear_work_locked();
        cv.notify_all();
        InLock lk2(*this);
        accepting = false;
    }
    fire_notify();
}

void Session::release_ingest_resources() {
    ist.vad.reset();
    ist.frames.clear();
    ist.frames.shrink_to_fit();
    ist.staging.clear();
    ist.staging.shrink_to_fit();
}

} // namespace vocaret
