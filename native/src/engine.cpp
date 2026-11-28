#include "engine.h"

#include "common.h"
#include "languages.h"
#include "sysinfo.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace parlance {

bool try_reserve(std::atomic<uint64_t> &used, uint64_t budget, uint64_t bytes);

namespace {

bool is_fake_path(const std::string &p) { return p.compare(0, 5, "fake:") == 0; }

} // namespace

bool try_reserve(std::atomic<uint64_t> &used, uint64_t budget, uint64_t bytes) {
    uint64_t cur = used.load();
    while (true) {
        if (budget != 0 && cur + bytes > budget) return false;
        if (used.compare_exchange_weak(cur, cur + bytes)) return true;
    }
}

Engine::Engine(const EngineConfig &cfg, parlance_log_fn log_fn, void *log_user, int log_level)
    : cfg_(cfg), log_(log_fn, log_user, log_level) {
#if PARLANCE_HAVE_WHISPER
    // whisper.cpp/ggml are compiled for one x86 SIMD level and pick nothing at
    // run time: on an older CPU the first vector instruction would kill the
    // process. Refuse here, before anything reaches that code.
    const std::string missing = missing_cpu_features(PARLANCE_X86_BASELINE_NAME);
    if (!missing.empty())
        fail(PARLANCE_ERR_UNSUPPORTED,
             "this CPU does not support " + missing +
                 ", which this build of the library requires (x86 baseline '" PARLANCE_X86_BASELINE_NAME
                 "'); use a build configured with -DPARLANCE_X86_BASELINE=avx or sse4");
#endif
    live_counters().engines++;
    // whisper/ggml print to stderr until a hook is installed; install ours
    // before anything can reach them.
    install_backend_log_hook();
}

Engine::~Engine() {
    if (!shutdown_.load()) destroy();
    live_counters().engines--;
}

void Engine::start() {
    {
        ScopedLogSink sink(&log_);
        if (!cfg_.vad_model_path.empty()) {
            silero_ = load_silero_model(cfg_.vad_model_path);
        } else {
            silero_ = embedded_silero_model(); // built in (nullptr without whisper.cpp)
            silero_embedded_ = silero_ != nullptr;
        }
        // The model bytes are held once per engine (sessions share them).
        if (silero_) mem_used_ += silero_->bytes.size();
    }
    running_.assign(cfg_.max_parallel_decodes, nullptr);
    try {
        for (uint32_t i = 0; i < cfg_.max_parallel_decodes; ++i)
            workers_.emplace_back([this, i] { worker_loop(static_cast<int>(i)); });
        ingest_thread_ = std::thread([this] { ingest_loop(); });
    } catch (...) {
        destroy();
        throw;
    }
    started_.store(true);
    PL_LOG(&log_, PARLANCE_LOG_INFO, "parlance: engine started (%u workers x %u threads, max %u sessions)",
           cfg_.max_parallel_decodes, cfg_.num_threads, cfg_.max_sessions);
}

void Engine::destroy() {
    if (shutdown_.exchange(true)) return;
    {
        std::lock_guard<std::mutex> lk(models_m_);
        for (auto &kv : models_)
            if (kv.second->loading) kv.second->abort_load.store(true);
    }
    {
        std::lock_guard<std::mutex> lk(sched_m_);
        for (auto &j : running_)
            if (j) j->abort.store(true);
        sched_cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lk(ingest_m_);
        ingest_cv_.notify_all();
    }
    for (auto &t : workers_)
        if (t.joinable()) t.join();
    workers_.clear();
    if (ingest_thread_.joinable()) ingest_thread_.join();
    reap_loaders(true);

    std::vector<std::shared_ptr<Session>> live;
    {
        std::lock_guard<std::mutex> lk(sessions_m_);
        for (auto &w : sessions_)
            if (auto s = w.lock()) live.push_back(std::move(s));
    }
    for (auto &s : live) {
        s->on_engine_shutdown();
        s->release_ingest_resources();
    }
    live.clear();
    {
        std::lock_guard<std::mutex> lk(sched_m_);
        for (auto &s : runq_) s->in_runq = false;
        runq_.clear();
        running_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(ingest_m_);
        ingest_q_.clear();
    }
    {
        // Release backends (whisper logs while freeing) without holding models_m_.
        std::map<std::string, std::shared_ptr<ModelEntry>> doomed;
        {
            std::lock_guard<std::mutex> lk(models_m_);
            doomed.swap(models_);
        }
        ScopedLogSink sink(&log_);
        for (auto &kv : doomed)
            if (kv.second->backend) kv.second->backend->release();
    }
    silero_.reset();
    PL_LOG(&log_, PARLANCE_LOG_INFO, "parlance: engine destroyed");
    log_.disable();
}

// ---------------------------------------------------------------- models ---

std::shared_ptr<ModelEntry> Engine::reserve_model_id(const std::string &id, const std::string &path,
                                                     uint64_t estimate, parlance_status *st, std::string *msg) {
    std::lock_guard<std::mutex> lk(models_m_);
    if (shutdown_.load()) {
        *st = PARLANCE_ERR_SHUTDOWN;
        *msg = "engine destroyed";
        return nullptr;
    }
    if (models_.count(id)) {
        *st = PARLANCE_ERR_MODEL_EXISTS;
        *msg = "model id '" + id + "' is already in use";
        return nullptr;
    }
    if (!try_reserve(mem_used_, cfg_.memory_budget_bytes, estimate)) {
        *st = PARLANCE_ERR_BUDGET_EXCEEDED;
        *msg = "loading '" + id + "' needs ~" + std::to_string(estimate >> 20) + " MiB, over memory_budget_bytes";
        return nullptr;
    }
    auto e = std::make_shared<ModelEntry>();
    e->id = id;
    e->path = path;
    e->loading = true;
    e->accounted = estimate;
    models_[id] = e;
    *st = PARLANCE_OK;
    return e;
}

void Engine::finish_load(const std::shared_ptr<ModelEntry> &e, uint32_t flags, double t0) {
    std::shared_ptr<BackendModel> be;
    try {
        if (is_fake_path(e->path)) {
            be = load_fake_model(e->path);
        } else {
            LoadOptions opt;
            opt.n_states = static_cast<int>(cfg_.max_parallel_decodes);
            opt.use_gpu = cfg_.gpu == PARLANCE_GPU_AUTO;
            opt.gpu_device = cfg_.gpu_device;
            opt.warmup = (flags & PARLANCE_MODEL_FLAG_WARMUP) != 0;
            opt.n_threads = static_cast<int>(cfg_.num_threads);
            opt.abort = &e->abort_load;
            opt.mem_counter = &mem_used_;
            // The file header decides the backend, never the name.
            if (sniff_model_family(e->path) == ModelFamily::Parakeet) be = load_parakeet_model(e->path, opt);
            else be = load_whisper_model(e->path, opt);
        }
    } catch (...) {
        std::lock_guard<std::mutex> lk(models_m_);
        auto it = models_.find(e->id);
        if (it != models_.end() && it->second == e) models_.erase(it);
        mem_used_ -= e->accounted;
        e->accounted = 0;
        e->loading = false;
        throw;
    }
    const uint64_t actual = be->memory_bytes();
    parlance_status bad = PARLANCE_OK;
    {
        std::lock_guard<std::mutex> lk(models_m_);
        auto it = models_.find(e->id);
        const bool still_ours = it != models_.end() && it->second == e;
        if (shutdown_.load() || !still_ours) {
            if (still_ours) models_.erase(it);
            bad = PARLANCE_ERR_SHUTDOWN;
        } else if (actual > e->accounted && !try_reserve(mem_used_, cfg_.memory_budget_bytes, actual - e->accounted)) {
            models_.erase(it);
            bad = PARLANCE_ERR_BUDGET_EXCEEDED;
        }
        if (bad != PARLANCE_OK) {
            mem_used_ -= e->accounted;
            e->accounted = 0;
            e->loading = false;
        } else {
            if (actual < e->accounted) mem_used_ -= e->accounted - actual;
            e->accounted = actual;
            e->backend = be;
            e->loading = false;
            e->load_ms = static_cast<uint32_t>(now_ms() - t0);
        }
    }
    // Backend release and logging happen outside models_m_ (both can call out).
    if (bad == PARLANCE_ERR_SHUTDOWN) {
        be->release();
        fail(PARLANCE_ERR_SHUTDOWN, "engine destroyed while loading '" + e->id + "'");
    }
    if (bad == PARLANCE_ERR_BUDGET_EXCEEDED) {
        be->release();
        fail(PARLANCE_ERR_BUDGET_EXCEEDED, "model '" + e->id + "' uses " + std::to_string(actual >> 20) +
                                               " MiB once loaded, over memory_budget_bytes");
    }
    PL_LOG(&log_, PARLANCE_LOG_INFO, "parlance: model '%s' loaded in %u ms (%llu MiB accounted)", e->id.c_str(),
           e->load_ms, static_cast<unsigned long long>(actual >> 20));
}

static uint64_t model_estimate(const std::string &path, uint32_t n_states, parlance_status *st, std::string *msg) {
    *st = PARLANCE_OK;
    if (is_fake_path(path)) return 0;
    const int64_t size = file_size_utf8(path);
    if (size < 0) {
        *st = PARLANCE_ERR_MODEL_NOT_FOUND;
        *msg = "cannot open model file '" + path + "'";
        return 0;
    }
    if (!whisper_backend_available()) {
        *st = PARLANCE_ERR_UNSUPPORTED;
        *msg = "this build has no whisper.cpp backend (PARLANCE_WHISPER=OFF); only fake: models load";
        return 0;
    }
    if (sniff_model_family(path) == ModelFamily::Parakeet)
        return estimate_parakeet_model_bytes(static_cast<uint64_t>(size), static_cast<int>(n_states));
    return estimate_whisper_model_bytes(static_cast<uint64_t>(size), static_cast<int>(n_states));
}

parlance_status Engine::load_model(const std::string &id, const std::string &path, uint32_t flags) {
    ScopedLogSink sink(&log_);
    parlance_status st;
    std::string msg;
    const uint64_t est = model_estimate(path, cfg_.max_parallel_decodes, &st, &msg);
    if (st != PARLANCE_OK) fail(st, msg);
    auto e = reserve_model_id(id, path, est, &st, &msg);
    if (!e) fail(st, msg);
    finish_load(e, flags, now_ms());
    return PARLANCE_OK;
}

parlance_status Engine::load_model_async(const std::string &id, const std::string &path, uint32_t flags,
                                         parlance_load_fn done, void *user) {
    parlance_status st;
    std::string msg;
    const uint64_t est = model_estimate(path, cfg_.max_parallel_decodes, &st, &msg);
    if (st != PARLANCE_OK) fail(st, msg);
    reap_loaders(false);
    auto e = reserve_model_id(id, path, est, &st, &msg);
    if (!e) fail(st, msg);
    auto rollback = [&] {
        std::lock_guard<std::mutex> mk(models_m_);
        auto it = models_.find(id);
        if (it != models_.end() && it->second == e) models_.erase(it);
        mem_used_ -= e->accounted;
        e->accounted = 0;
    };
    std::shared_ptr<Engine> self;
    std::shared_ptr<std::atomic<bool>> finished;
    std::unique_lock<std::mutex> lk(loaders_m_);
    // destroy() sets shutdown_ before it takes loaders_m_ to join loaders, so
    // checking here under the lock means no loader can start after destroy
    // began (R12): the call fails cleanly and `done` is never called.
    if (shutdown_.load()) {
        lk.unlock();
        rollback();
        fail(PARLANCE_ERR_SHUTDOWN, "engine destroyed");
    }
    std::list<Loader>::iterator slot;
    try {
        self = shared_from_this();
        finished = std::make_shared<std::atomic<bool>>(false);
        // Reserve the slot first: once the thread runs, nothing may throw.
        loaders_.emplace_back();
        slot = std::prev(loaders_.end());
        slot->done = finished;
    } catch (...) {
        lk.unlock();
        rollback();
        throw;
    }
    const double t0 = now_ms();
    try {
        slot->thread = std::thread([self, e, flags, done, user, finished, t0] {
            ScopedLogSink sink(&self->log_);
            parlance_status rs = PARLANCE_OK;
            std::string rmsg;
            try {
                self->finish_load(e, flags, t0);
            } catch (const Error &err) {
                rs = self->shutdown_.load() ? PARLANCE_ERR_SHUTDOWN : err.status();
                rmsg = err.what();
            } catch (const std::bad_alloc &) {
                rs = PARLANCE_ERR_OUT_OF_MEMORY;
                rmsg = "out of memory while loading";
            } catch (...) {
                rs = PARLANCE_ERR_INTERNAL;
                rmsg = "internal error while loading";
            }
            if (done) done(user, e->id.c_str(), rs, rmsg.c_str());
            finished->store(true);
        });
    } catch (...) {
        // Thread creation failed: nothing runs, `done` is never called.
        loaders_.erase(slot);
        lk.unlock();
        rollback();
        throw;
    }
    return PARLANCE_OK;
}

void Engine::reap_loaders(bool all) {
    std::list<Loader> done;
    {
        std::lock_guard<std::mutex> lk(loaders_m_);
        for (auto it = loaders_.begin(); it != loaders_.end();) {
            if (all || it->done->load()) {
                done.splice(done.end(), loaders_, it++);
            } else {
                ++it;
            }
        }
    }
    for (auto &l : done)
        if (l.thread.joinable()) l.thread.join();
}

parlance_status Engine::unload_model(const std::string &id) {
    if (shutdown_.load()) return PARLANCE_ERR_SHUTDOWN;
    std::shared_ptr<BackendModel> be;
    {
        std::lock_guard<std::mutex> lk(models_m_);
        auto it = models_.find(id);
        if (it == models_.end() || it->second->loading) fail(PARLANCE_ERR_MODEL_NOT_LOADED, "no model '" + id + "'");
        if (it->second->open_sessions > 0)
            fail(PARLANCE_ERR_MODEL_IN_USE, "model '" + id + "' is used by " +
                                                std::to_string(it->second->open_sessions) + " open session(s)");
        mem_used_ -= it->second->accounted;
        it->second->accounted = 0;
        be = std::move(it->second->backend);
        models_.erase(it);
    }
    // Freed here unless a closed session's decode still holds it; then the
    // last reference frees it on that worker.
    ScopedLogSink sink(&log_);
    be.reset();
    return PARLANCE_OK;
}

parlance_status Engine::model_info(const std::string &id, parlance_model_info &info) {
    if (shutdown_.load()) return PARLANCE_ERR_SHUTDOWN;
    std::lock_guard<std::mutex> lk(models_m_);
    auto it = models_.find(id);
    if (it == models_.end() || it->second->loading) fail(PARLANCE_ERR_MODEL_NOT_LOADED, "no model '" + id + "'");
    std::memset(&info, 0, sizeof(info));
    info.struct_size = sizeof(info);
    const BackendModel &be = *it->second->backend;
    be.fill_info(info);
    std::snprintf(info.family, sizeof(info.family), "%s", be.family());
    const BackendCaps c = be.caps();
    info.capabilities = (c.language_select ? PARLANCE_MODEL_CAP_LANGUAGE_SELECT : 0u) |
                        (c.language_detect ? PARLANCE_MODEL_CAP_LANGUAGE_DETECT : 0u) |
                        (c.prompt ? PARLANCE_MODEL_CAP_PROMPT : 0u) | (c.logit_bias ? PARLANCE_MODEL_CAP_VOCAB_BIAS : 0u);
    info.memory_bytes = it->second->accounted;
    info.load_ms = it->second->load_ms;
    std::snprintf(info.id, sizeof(info.id), "%s", id.c_str());
    return PARLANCE_OK;
}

std::shared_ptr<BackendModel> Engine::find_backend(const std::string &id) {
    std::lock_guard<std::mutex> lk(models_m_);
    auto it = models_.find(id);
    if (it == models_.end() || it->second->loading) return nullptr;
    return it->second->backend;
}

// -------------------------------------------------------------- sessions ---

parlance_status Engine::open_session(SessionConfig cfg, std::shared_ptr<const ContextSnapshot> ctx,
                                     std::shared_ptr<Session> &out) {
    if (shutdown_.load()) fail(PARLANCE_ERR_SHUTDOWN, "engine destroyed");
    std::vector<std::shared_ptr<ModelEntry>> entries;
    std::shared_ptr<BackendModel> be, pbe;
    uint64_t bytes = 0;
    {
        std::lock_guard<std::mutex> lk(models_m_);
        auto lookup = [&](const std::string &id) {
            auto it = models_.find(id);
            if (it == models_.end() || it->second->loading || !it->second->backend)
                fail(PARLANCE_ERR_MODEL_NOT_LOADED, "no loaded model '" + id + "'");
            for (const auto &l : cfg.languages)
                if (!it->second->backend->supports_language(l))
                    fail(PARLANCE_ERR_UNSUPPORTED, it->second->backend->multilingual()
                                                       ? "model '" + id + "' does not support language '" + l + "'"
                                                       : "model '" + id + "' is English-only; language '" + l +
                                                             "' is not supported");
            return it->second;
        };
        auto e1 = lookup(cfg.model_id);
        be = e1->backend;
        entries.push_back(e1);
        if (cfg.partial_model_id != cfg.model_id) {
            auto e2 = lookup(cfg.partial_model_id);
            pbe = e2->backend;
            if (e2 != e1) entries.push_back(e2);
        }
        // AUTO: Silero when the engine has one (built in, or vad_model_path).
        // The FakeBackend keeps the energy VAD with the built-in model (its
        // tests drive sessions with tones, which Silero rightly ignores);
        // an explicit vad_model_path applies to it too.
        if (cfg.vad_mode == PARLANCE_VAD_AUTO)
            cfg.vad_mode = silero_ && !(silero_embedded_ && std::string(be->family()) == "fake") ? PARLANCE_VAD_SILERO
                                                                                               : PARLANCE_VAD_ENERGY;
        if (cfg.vad_mode == PARLANCE_VAD_SILERO && !silero_)
            fail(PARLANCE_ERR_UNSUPPORTED, "vad_mode SILERO: this build has no built-in Silero VAD (built without whisper.cpp) and the engine has no vad_model_path");
        bytes = estimate_session_bytes(cfg, cfg.vad_mode == PARLANCE_VAD_SILERO);
        std::lock_guard<std::mutex> sl(sessions_m_);
        if (sessions_open_ >= cfg_.max_sessions)
            fail(PARLANCE_ERR_TOO_MANY_SESSIONS, "max_sessions (" + std::to_string(cfg_.max_sessions) + ") reached");
        if (!try_reserve(mem_used_, cfg_.memory_budget_bytes, bytes))
            fail(PARLANCE_ERR_BUDGET_EXCEEDED, "a session needs ~" + std::to_string(bytes >> 10) +
                                                   " KiB of buffers, over memory_budget_bytes");
        sessions_open_++;
        for (auto &e : entries) e->open_sessions++;
    }
    std::shared_ptr<Session> s;
    try {
        s = std::make_shared<Session>(shared_from_this(), std::move(cfg), entries, be, pbe);
        s->context = std::move(ctx);
        std::lock_guard<std::mutex> sl(sessions_m_);
        sessions_.push_back(s);
    } catch (...) {
        std::lock_guard<std::mutex> lk(models_m_);
        for (auto &e : entries) e->open_sessions--;
        std::lock_guard<std::mutex> sl(sessions_m_);
        sessions_open_--;
        mem_used_ -= bytes;
        throw;
    }
    out = std::move(s);
    return PARLANCE_OK;
}

void Engine::session_closed(Session &s) {
    {
        std::lock_guard<std::mutex> lk(models_m_);
        for (const auto &e : s.model_entries)
            if (e && e->open_sessions > 0) e->open_sessions--;
    }
    {
        std::lock_guard<std::mutex> lk(sessions_m_);
        if (sessions_open_ > 0) sessions_open_--;
        sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                       [&](const std::weak_ptr<Session> &w) {
                                           auto p = w.lock();
                                           return !p || p.get() == &s;
                                       }),
                        sessions_.end());
    }
    mem_used_ -= s.accounted_bytes;
}

parlance_status Engine::stats(parlance_engine_stats &out) {
    std::memset(&out, 0, sizeof(out));
    out.struct_size = sizeof(out);
    {
        std::lock_guard<std::mutex> lk(sessions_m_);
        out.sessions_open = sessions_open_;
    }
    {
        std::lock_guard<std::mutex> lk(models_m_);
        uint32_t n = 0;
        for (auto &kv : models_)
            if (!kv.second->loading) ++n;
        out.models_loaded = n;
    }
    {
        std::lock_guard<std::mutex> lk(sched_m_);
        uint32_t q = 0;
        for (auto &s : runq_) {
            std::lock_guard<std::mutex> sl(s->m);
            if ((!s->segq.empty() && s->segq.front()->ready && !s->seg_inflight) || (s->live && s->live->partial_wanted && !s->part_inflight)) ++q;
        }
        out.decodes_queued = q;
    }
    out.memory_bytes = mem_used_.load();
    out.memory_budget_bytes = cfg_.memory_budget_bytes;
    out.decodes_total = decodes_total_.load();
    out.partial_decodes_skipped = partial_skipped_.load();
    out.audio_ms_total = audio_ms_total_.load();
    out.decode_ms_total = decode_ms_total_.load();
    return shutdown_.load() ? PARLANCE_ERR_SHUTDOWN : PARLANCE_OK;
}

// --------------------------------------------------------------- threads ---

void Engine::kick_ingest(const std::shared_ptr<Session> &s) {
    if (shutdown_.load(std::memory_order_acquire)) return;
    if (s->ingest_queued.exchange(true)) return;
    std::lock_guard<std::mutex> lk(ingest_m_);
    if (shutdown_.load()) return;
    try {
        ingest_q_.push_back(s);
    } catch (...) {
        // Out of memory: without this the flag stays set and every later kick
        // returns early, so the session would never be ingested again.
        s->ingest_queued.store(false);
        throw;
    }
    ingest_cv_.notify_one();
}

void Engine::kick_scheduler(const std::shared_ptr<Session> &s) {
    std::lock_guard<std::mutex> lk(sched_m_);
    if (shutdown_.load()) return;
    if (!s->in_runq) {
        s->in_runq = true;
        runq_.push_back(s);
    }
    sched_cv_.notify_all();
}

void Engine::abort_partials_for_segment() {
    // A commit or final is waiting and every worker is busy: preempt the most recently
    // started partial so finals are never stuck behind speculative work.
    std::lock_guard<std::mutex> lk(sched_m_);
    if (idle_workers_ > 0) return;
    Job *victim = nullptr;
    for (auto &j : running_) {
        if (j && j->kind == JobKind::Partial && !j->abort.load()) {
            if (!victim || j->started_ms > victim->started_ms) victim = j.get();
        }
    }
    if (victim) victim->abort.store(true);
}

void Engine::ingest_loop() {
    ScopedLogSink sink(&log_);
    while (true) {
        std::shared_ptr<Session> s;
        {
            std::unique_lock<std::mutex> lk(ingest_m_);
            ingest_cv_.wait(lk, [&] { return shutdown_.load() || !ingest_q_.empty(); });
            if (shutdown_.load()) return;
            s = std::move(ingest_q_.front());
            ingest_q_.pop_front();
        }
        s->ingest_queued.store(false);
        bool again = false;
        parlance_status failed = PARLANCE_OK;
        try {
            again = ingest_round(*s, s);
        } catch (const std::bad_alloc &) {
            failed = PARLANCE_ERR_OUT_OF_MEMORY;
        } catch (...) {
            failed = PARLANCE_ERR_INTERNAL;
        }
        if (failed != PARLANCE_OK) {
            // Nothing above allocated; reporting is best effort (an ERROR
            // event needs memory) and must never take the thread down.
            PL_LOG(&log_, PARLANCE_LOG_ERROR, "parlance: ingest round failed (%s)", parlance_status_string(failed));
            bool notify = false;
            try {
                std::lock_guard<std::mutex> lk(s->m);
                EventSpec ev;
                ev.kind = PARLANCE_EVENT_ERROR;
                ev.status = failed;
                ev.message = "ingest failed";
                ev.utterance_id = s->last_utt_id;
                notify = s->enqueue(std::move(ev));
            } catch (...) {
            }
            if (notify) s->fire_notify();
            again = failed == PARLANCE_ERR_OUT_OF_MEMORY; // memory may come back; a logic error would just repeat
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        try {
            if (again) kick_ingest(s);
        } catch (...) {
            s->ingest_queued.store(false);
        }
    }
}

} // namespace parlance
