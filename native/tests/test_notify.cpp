// Notify hook: edge-triggered, immediate call when events are queued at
// install, never after set_notify(NULL)/close return, once on engine destroy.
#include "test_util.h"

namespace {

struct Hook {
    std::atomic<int> calls{0};
    std::atomic<bool> forbidden{false}; // set when the hook must no longer run
    std::atomic<int> violations{0};
    std::atomic<bool> slow{false};
};

void hook_fn(void *user) {
    auto *h = static_cast<Hook *>(user);
    if (h->forbidden.load()) h->violations++;
    if (h->slow.load()) t::sleep_ms(30);
    h->calls++;
}

void test_edge_triggered() {
    t::Engine eng;
    eng.load("m", "fake:delay=10");
    vocaret_session *s = t::open(eng.e, t::session_config());
    Hook h;
    CHECK_ST(vocaret_session_set_notify(s, hook_fn, &h), VOCARET_OK);
    CHECK_EQ(h.calls.load(), 0); // nothing queued yet
    std::vector<float> a = t::tone(1.0);
    t::append(a, t::silence(1.0));
    t::push_all(s, a);
    // Without polling, several events accumulate but the queue went from
    // empty to non-empty only once.
    t::sleep_ms(500);
    CHECK_EQ(h.calls.load(), 1);
    vocaret_event *e = nullptr;
    int n = 0;
    while (vocaret_session_poll(s, 0, &e) == VOCARET_OK && e) {
        vocaret_event_free(e);
        ++n;
    }
    CHECK(n >= 2);
    // Next event after the queue drained: one more call.
    t::push_all(s, a);
    t::sleep_ms(300);
    CHECK(h.calls.load() >= 2);
    vocaret_session_close(s);
}

void test_install_with_queued_events() {
    t::Engine eng;
    eng.load("m", "fake:");
    vocaret_session *s = t::open(eng.e, t::session_config());
    t::push_all(s, t::tone(0.5));
    t::sleep_ms(200); // SPEECH_START queued
    Hook h;
    CHECK_ST(vocaret_session_set_notify(s, hook_fn, &h), VOCARET_OK);
    CHECK_EQ(h.calls.load(), 1); // called once, immediately
    vocaret_session_close(s);
}

void test_remove_and_close() {
    t::Engine eng(2);
    eng.load("m", "fake:delay=5");
    // set_notify(NULL): once it returns the hook never runs again, even while
    // events keep coming and the hook is slow.
    for (int round = 0; round < 3; ++round) {
        vocaret_session *s = t::open(eng.e, t::session_config());
        Hook h;
        h.slow = true;
        CHECK_ST(vocaret_session_set_notify(s, hook_fn, &h), VOCARET_OK);
        std::atomic<bool> stop{false};
        std::thread pusher([&] {
            std::vector<float> a = t::tone(0.3);
            t::append(a, t::silence(0.8));
            while (!stop.load()) {
                vocaret_session_push_audio(s, a.data(), a.size());
                vocaret_event *e = nullptr;
                while (vocaret_session_poll(s, 0, &e) == VOCARET_OK && e) vocaret_event_free(e);
                t::sleep_ms(3);
            }
        });
        t::sleep_ms(150);
        CHECK_ST(vocaret_session_set_notify(s, nullptr, nullptr), VOCARET_OK);
        h.forbidden = true;
        t::sleep_ms(300);
        stop = true;
        pusher.join();
        CHECK_EQ(h.violations.load(), 0);
        CHECK(h.calls.load() >= 1);
        vocaret_session_close(s);
    }
    // close(): same guarantee.
    for (int round = 0; round < 3; ++round) {
        vocaret_session *s = t::open(eng.e, t::session_config());
        Hook h;
        h.slow = true;
        CHECK_ST(vocaret_session_set_notify(s, hook_fn, &h), VOCARET_OK);
        std::vector<float> a = t::tone(1.0);
        t::append(a, t::silence(1.0));
        t::push_all(s, a);
        t::sleep_ms(20 * round);
        vocaret_session_close(s);
        h.forbidden = true;
        t::sleep_ms(300);
        CHECK_EQ(h.violations.load(), 0);
    }
}

void test_engine_destroy_wakes() {
    Hook h1, h2;
    vocaret_session *s1, *s2;
    {
        t::Engine eng;
        eng.load("m", "fake:");
        s1 = t::open(eng.e, t::session_config());
        s2 = t::open(eng.e, t::session_config());
        CHECK_ST(vocaret_session_set_notify(s1, hook_fn, &h1), VOCARET_OK);
        CHECK_ST(vocaret_session_set_notify(s2, hook_fn, &h2), VOCARET_OK);
        eng.destroy();
    }
    CHECK_EQ(h1.calls.load(), 1);
    CHECK_EQ(h2.calls.load(), 1);
    // After shutdown set_notify(NULL) reports SHUTDOWN but still removes the hook.
    CHECK_ST(vocaret_session_set_notify(s1, nullptr, nullptr), VOCARET_ERR_SHUTDOWN);
    vocaret_event *e = nullptr;
    CHECK_ST(vocaret_session_poll(s1, 0, &e), VOCARET_ERR_SHUTDOWN);
    vocaret_session_close(s1);
    vocaret_session_close(s2);
    CHECK_EQ(h1.calls.load(), 1);
}

} // namespace

int main() {
    test_edge_triggered();
    test_install_with_queued_events();
    test_remove_and_close();
    test_engine_destroy_wakes();
    return t::finish("test_notify");
}
