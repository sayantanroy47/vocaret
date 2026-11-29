// Engine: decode workers, the ingest thread, loader threads, the model
// registry, scheduling and accounting.
#pragma once

#include "backend.h"
#include "log.h"
#include "session.h"
#include "vad.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vocaret {

struct EngineConfig {
    uint32_t num_threads = 4;
    uint32_t max_parallel_decodes = 1;
    uint32_t max_sessions = 16;
    uint64_t memory_budget_bytes = 0;
    int gpu = VOCARET_GPU_AUTO;
    int gpu_device = 0;
    std::string vad_model_path;
};

struct ModelEntry {
    std::string id;
    std::string path;
    std::shared_ptr<BackendModel> backend; // null while loading
    bool loading = false;
    std::atomic<bool> abort_load{false};
    uint32_t open_sessions = 0;            // Engine::models_m_
    uint64_t accounted = 0;
    uint32_t load_ms = 0;
};

struct JobResult;

// Lock-free reservation against a budget (0 = unlimited).
bool try_reserve(std::atomic<uint64_t> &used, uint64_t budget, uint64_t bytes);

class Engine : public std::enable_shared_from_this<Engine> {
public:
    Engine(const EngineConfig &cfg, vocaret_log_fn log_fn, void *log_user, int log_level);
    ~Engine();

    void start();
    void destroy();
    bool is_shutdown() const { return shutdown_.load(std::memory_order_acquire); }

    // Models.
    vocaret_status load_model(const std::string &id, const std::string &path, uint32_t flags);
    vocaret_status load_model_async(const std::string &id, const std::string &path, uint32_t flags,
                                     vocaret_load_fn done, void *user);
    vocaret_status unload_model(const std::string &id);
    vocaret_status model_info(const std::string &id, vocaret_model_info &info);

    // Sessions.
    vocaret_status open_session(SessionConfig cfg, std::shared_ptr<const ContextSnapshot> ctx,
                                 std::shared_ptr<Session> &out);
    void session_closed(Session &s);

    vocaret_status stats(vocaret_engine_stats &out);
    std::shared_ptr<BackendModel> find_backend(const std::string &id);

    // Called by sessions.
    void kick_ingest(const std::shared_ptr<Session> &s);
    void kick_scheduler(const std::shared_ptr<Session> &s);
    void abort_partials_for_segment();
    void note_partial_skipped(uint64_t n = 1) { partial_skipped_ += n; }
    void release_memory(uint64_t bytes) { mem_used_ -= bytes; }

    LogSink &log() { return log_; }
    const EngineConfig &config() const { return cfg_; }
    std::shared_ptr<const SileroModelData> silero_model() const { return silero_; }
    uint32_t compute_threads() const { return cfg_.num_threads; }
    // Threads for a PARTIAL decode. Partials run every few hundred ms on a
    // few seconds of audio, where many threads mostly wait on each other: a
    // quarter of the compute threads (2..4) halves the CPU partials cost with
    // little change in how often they come. Finals and commits use them all.
    uint32_t partial_threads() const {
        return std::min<uint32_t>(cfg_.num_threads, std::clamp<uint32_t>(cfg_.num_threads / 4, 2, 4));
    }

private:
    friend class Session;

    // Threads.
    void ingest_loop();
    void worker_loop(int index);

    // Ingest (ingest.cpp).
    bool ingest_round(Session &s, const std::shared_ptr<Session> &sp);

    // Decode (decode.cpp).
    std::shared_ptr<Job> pick_job_locked(double now, double *wait_ms, std::vector<std::shared_ptr<Session>> &retired);
    void run_job(Job &job, JobResult &res);
    void publish(Job &job, JobResult &res);
    void publish_failed(Job &job) noexcept;

    std::shared_ptr<ModelEntry> reserve_model_id(const std::string &id, const std::string &path, uint64_t estimate,
                                                 vocaret_status *st, std::string *msg);
    void finish_load(const std::shared_ptr<ModelEntry> &e, uint32_t flags, double t0);
    void reap_loaders(bool all);

    EngineConfig cfg_;
    LogSink log_;
    std::atomic<bool> shutdown_{false};
    std::atomic<bool> started_{false};
    std::shared_ptr<const SileroModelData> silero_;
    bool silero_embedded_ = false; // silero_ is the built-in model (no vad_model_path)

    // Models.
    std::mutex models_m_;
    std::map<std::string, std::shared_ptr<ModelEntry>> models_;

    // Sessions.
    std::mutex sessions_m_;
    std::vector<std::weak_ptr<Session>> sessions_;
    uint32_t sessions_open_ = 0;

    // Scheduling.
    std::mutex sched_m_;
    std::condition_variable sched_cv_;
    std::list<std::shared_ptr<Session>> runq_;
    std::vector<std::shared_ptr<Job>> running_;
    int idle_workers_ = 0;

    // Ingest.
    std::mutex ingest_m_;
    std::condition_variable ingest_cv_;
    std::deque<std::shared_ptr<Session>> ingest_q_;

    std::vector<std::thread> workers_;
    std::thread ingest_thread_;

    struct Loader {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex loaders_m_;
    std::list<Loader> loaders_;

    // Stats / accounting.
    std::atomic<uint64_t> mem_used_{0};
    std::atomic<uint64_t> decodes_total_{0};
    std::atomic<uint64_t> partial_skipped_{0};
    std::atomic<uint64_t> audio_ms_total_{0};
    std::atomic<uint64_t> decode_ms_total_{0};
};

} // namespace vocaret
