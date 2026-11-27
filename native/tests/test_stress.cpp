// Concurrency stress: many threads hammer shared sessions with every call
// while others open/close sessions and load/unload models. Must not crash,
// deadlock or leak (checked with the debug live-object counters).
#include "test_util.h"

#include <mutex>
#include <random>

namespace {

double duration_s() {
    const char *e = std::getenv("PARLANCE_STRESS_SECONDS");
    return e ? std::atof(e) : 4.0;
}

void notify_counter(void *user) { static_cast<std::atomic<int> *>(user)->fetch_add(1); }

void run() {
    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    ec.max_parallel_decodes = 3;
    ec.num_threads = 1;
    ec.max_sessions = 64;
    parlance_engine *e = nullptr;
    REQUIRE(parlance_engine_create(&ec, &e) == PARLANCE_OK);
    parlance_model_config m;
    parlance_model_config_init(&m);
    m.id = "m";
    m.path = "fake:delay=3";
    REQUIRE(parlance_engine_load_model(e, &m) == PARLANCE_OK);

    const int n_shared = 4;
    std::vector<parlance_session *> shared;
    std::vector<std::atomic<int>> notify_counts(n_shared);
    for (int i = 0; i < n_shared; ++i) {
        parlance_session_config c = t::session_config();
        c.partial_interval_ms = 50;
        c.max_queued_events = 16;
        c.max_buffered_audio_ms = 1500;
        c.overrun_policy = i % 2 ? PARLANCE_OVERRUN_DROP_OLDEST : PARLANCE_OVERRUN_REJECT;
        c.languages = i == 3 ? "en,de" : "en";
        c.input_sample_rate = i == 2 ? 48000 : 16000;
        shared.push_back(t::open(e, c));
        parlance_session_set_notify(shared.back(), notify_counter, &notify_counts[size_t(i)]);
    }
    std::vector<float> audio = t::tone(0.4);
    t::append(audio, t::silence(0.3));
    t::append(audio, t::noise(0.2, 0.2f));
    std::vector<float> audio48 = t::tone(0.4, 220, 0.3f, 48000);

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> ops{0};
    std::vector<std::thread> threads;
    const int n_hammer = 8;
    for (int ti = 0; ti < n_hammer; ++ti) {
        threads.emplace_back([&, ti] {
            std::mt19937 rng(1234u + unsigned(ti));
            const char *vocab[] = {"Kubernetes", "Postgres"};
            while (!stop.load()) {
                const int si = int(rng() % n_shared);
                parlance_session *s = shared[size_t(si)];
                const unsigned op = rng() % 100;
                if (op < 40) {
                    const auto &a = si == 2 ? audio48 : audio;
                    size_t off = rng() % (a.size() / 2);
                    size_t n = 1 + rng() % 2000;
                    if (off + n > a.size()) n = a.size() - off;
                    parlance_status st = parlance_session_push_audio(s, a.data() + off, n);
                    CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_OVERRUN || st == PARLANCE_ERR_INVALID_STATE);
                } else if (op < 70) {
                    parlance_event *ev = nullptr;
                    parlance_status st = parlance_session_poll(s, rng() % 3, &ev);
                    CHECK(st == PARLANCE_OK);
                    if (ev) {
                        CHECK(ev->text && ev->message);
                        CHECK(ev->stable_bytes <= std::strlen(ev->text) || ev->kind != PARLANCE_EVENT_PARTIAL);
                        parlance_event_free(ev);
                    }
                } else if (op < 78) {
                    parlance_level lv;
                    lv.struct_size = sizeof(lv);
                    CHECK_ST(parlance_session_get_level(s, &lv), PARLANCE_OK);
                } else if (op < 84) {
                    parlance_context ctx;
                    parlance_context_init(&ctx);
                    ctx.vocabulary = vocab;
                    ctx.vocabulary_count = rng() % 3;
                    ctx.preceding_text = "so far";
                    CHECK_ST(parlance_session_set_context(s, &ctx), PARLANCE_OK);
                } else if (op < 89) {
                    CHECK_ST(parlance_session_reset(s), PARLANCE_OK);
                } else if (op < 93) {
                    CHECK_ST(parlance_session_cancel(s), PARLANCE_OK);
                } else if (op < 97) {
                    parlance_status st = parlance_session_finish(s);
                    CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_INVALID_STATE);
                } else {
                    parlance_engine_stats stt;
                    stt.struct_size = sizeof(stt);
                    CHECK_ST(parlance_engine_get_stats(e, &stt), PARLANCE_OK);
                }
                ops++;
            }
        });
    }
    // Churn: sessions opened and closed (sometimes mid-decode), models
    // loaded/unloaded, notify hooks swapped.
    threads.emplace_back([&] {
        std::mt19937 rng(99);
        int k = 0;
        while (!stop.load()) {
            parlance_model_config mm;
            parlance_model_config_init(&mm);
            std::string id = "x" + std::to_string(k++ % 3);
            mm.id = id.c_str();
            mm.path = "fake:delay=2";
            parlance_status st = parlance_engine_load_model(e, &mm);
            CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_MODEL_EXISTS);
            parlance_session_config c = t::session_config(id.c_str());
            parlance_session *s = nullptr;
            st = parlance_session_open(e, &c, &s);
            CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_MODEL_NOT_LOADED);
            if (s) {
                std::atomic<int> cnt{0};
                parlance_session_set_notify(s, notify_counter, &cnt);
                parlance_session_push_audio(s, audio.data(), audio.size());
                t::sleep_ms(int(rng() % 20));
                if (rng() % 2) parlance_session_finish(s);
                parlance_session_close(s); // returns with the hook gone
            }
            st = parlance_engine_unload_model(e, id.c_str());
            CHECK(st == PARLANCE_OK || st == PARLANCE_ERR_MODEL_IN_USE || st == PARLANCE_ERR_MODEL_NOT_LOADED);
            ops++;
        }
    });
    // Notify hooks replaced on the shared sessions.
    threads.emplace_back([&] {
        std::atomic<int> local{0};
        int k = 0;
        while (!stop.load()) {
            const int si = k++ % n_shared;
            parlance_session_set_notify(shared[size_t(si)], k % 2 ? notify_counter : nullptr,
                                        k % 2 ? static_cast<void *>(&local) : nullptr);
            parlance_session_set_notify(shared[size_t(si)], notify_counter, &notify_counts[size_t(si)]);
            t::sleep_ms(1);
        }
    });

    // Watchdog: a deadlock shows up as no progress.
    const double t_end = t::now_ms() + duration_s() * 1000.0;
    uint64_t last_ops = 0;
    double last_progress = t::now_ms();
    while (t::now_ms() < t_end) {
        t::sleep_ms(100);
        const uint64_t o = ops.load();
        if (o != last_ops) {
            last_ops = o;
            last_progress = t::now_ms();
        } else if (t::now_ms() - last_progress > 20000) {
            std::fprintf(stderr, "no progress for 20 s: deadlock\n");
            std::abort();
        }
    }
    stop = true;
    for (auto &th : threads) th.join();
    std::printf("stress: %llu operations\n", static_cast<unsigned long long>(ops.load()));

    // Engine destroy with the shared sessions still open, then close them.
    parlance_engine_destroy(e);
    for (auto *s : shared) parlance_session_close(s);
    auto c = t::counts();
    CHECK_EQ(c.sessions, 0);
    CHECK_EQ(c.engines, 0);
    CHECK_EQ(c.events, 0);
    CHECK_EQ(c.jobs, 0);
    CHECK_EQ(c.models, 0);
    CHECK_EQ(c.handles, 0);
}

} // namespace

int main() {
    run();
    return t::finish("test_stress");
}
