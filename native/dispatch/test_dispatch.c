/* Test of the dispatch loader, in plain C like a host would use it.
 *
 *   test_dispatch            the CPU's own choice must load and run a session
 *   test_dispatch <name>     with PARLANCE_DISPATCH_BASELINE=<name>: that library must be the one in use
 *   test_dispatch missing    no library can be found: every call fails cleanly, nothing crashes
 */
#include "parlance.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *parlance_dispatch_baseline(void); /* loader extra, see parlance_dispatch.c */

static int failures = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);   \
            ++failures;                                                                \
        }                                                                              \
    } while (0)

static int test_missing(void) {
    parlance_engine_config ec;
    parlance_session_config sc;
    parlance_engine *e = (parlance_engine *)0x1;
    parlance_event *ev = (parlance_event *)0x1;
    const char *msg;

    CHECK(strcmp(parlance_dispatch_baseline(), "") == 0);
    CHECK(parlance_abi_version() == PARLANCE_ABI_VERSION);
    CHECK(strstr(parlance_build_info(), "no engine library loaded") != NULL);
    CHECK(strcmp(parlance_status_string(PARLANCE_ERR_UNSUPPORTED), "unsupported") == 0);

    memset(&ec, 0xA5, sizeof(ec));
    parlance_engine_config_init(&ec);
    CHECK(ec.struct_size == sizeof(ec));
    CHECK(ec.num_threads == 0 && ec.log_fn == NULL); /* zeroed, not junk */
    memset(&sc, 0xA5, sizeof(sc));
    parlance_session_config_init(&sc);
    CHECK(sc.struct_size == sizeof(sc) && sc.model_id == NULL);

    CHECK(parlance_engine_create(&ec, &e) == PARLANCE_ERR_UNSUPPORTED);
    CHECK(e == NULL);
    msg = parlance_last_error_message();
    CHECK(msg && strstr(msg, "no engine library could be loaded") != NULL);
    CHECK(msg && strstr(msg, "nosuch") != NULL); /* names the file it tried */
    printf("message without a library:\n%s\n", msg ? msg : "(null)");

    /* Calls on handles that cannot exist are harmless. */
    CHECK(parlance_session_poll(NULL, 0, &ev) == PARLANCE_ERR_UNSUPPORTED);
    CHECK(ev == NULL);
    CHECK(parlance_session_push_audio(NULL, NULL, 0) == PARLANCE_ERR_UNSUPPORTED);
    parlance_event_free(NULL);
    parlance_session_close(NULL);
    parlance_engine_destroy(NULL);
    return failures;
}

static int test_session(const char *expect) {
    parlance_engine_config ec;
    parlance_model_config mc;
    parlance_session_config sc;
    parlance_engine *e = NULL;
    parlance_session *s = NULL;
    static float pcm[16000 * 2];
    int i, finished = 0, finals = 0, guard = 0;
    char text[256] = "";

    printf("build info: %s\nbaseline in use: %s\n", parlance_build_info(), parlance_dispatch_baseline());
    CHECK(parlance_abi_version() == PARLANCE_ABI_VERSION);
    CHECK(strlen(parlance_dispatch_baseline()) > 0);
    if (expect) CHECK(strcmp(parlance_dispatch_baseline(), expect) == 0);

    parlance_engine_config_init(&ec);
    ec.num_threads = 2;
    if (parlance_engine_create(&ec, &e) != PARLANCE_OK) {
        fprintf(stderr, "engine_create: %s\n", parlance_last_error_message());
        return ++failures;
    }
    parlance_model_config_init(&mc);
    mc.id = "m";
    mc.path = "fake:hello from the dispatched engine";
    CHECK(parlance_engine_load_model(e, &mc) == PARLANCE_OK);

    parlance_session_config_init(&sc);
    sc.model_id = "m";
    sc.languages = "en";
    sc.vad_mode = PARLANCE_VAD_ENERGY;
    CHECK(parlance_session_open(e, &sc, &s) == PARLANCE_OK);
    if (!s) {
        fprintf(stderr, "session_open: %s\n", parlance_last_error_message());
        parlance_engine_destroy(e);
        return ++failures;
    }
    /* 1.2 s of a harmonic, speech-like signal, then silence. */
    for (i = 0; i < 16000 * 2; ++i) {
        const double t = (double)i / 16000.0;
        double v = 0;
        int h;
        if (i < 19200) {
            for (h = 1; h <= 8; ++h) v += sin(2 * 3.14159265358979 * 140.0 * h * t) / h;
            v *= 0.15 * (0.5 + 0.5 * sin(2 * 3.14159265358979 * 4.0 * t));
        }
        pcm[i] = (float)v;
    }
    CHECK(parlance_session_push_audio(s, pcm, 16000 * 2) == PARLANCE_OK);
    CHECK(parlance_session_finish(s) == PARLANCE_OK);
    while (!finished && guard++ < 400) {
        parlance_event *ev = NULL;
        if (parlance_session_poll(s, 50, &ev) != PARLANCE_OK) break;
        if (!ev) continue;
        if (ev->kind == PARLANCE_EVENT_FINAL) {
            ++finals;
            snprintf(text, sizeof(text), "%s", ev->text);
        }
        if (ev->kind == PARLANCE_EVENT_FINISHED) finished = 1;
        parlance_event_free(ev);
    }
    printf("final: \"%s\"\n", text);
    CHECK(finished);
    CHECK(finals == 1);
    CHECK(strstr(text, "dispatched engine") != NULL);
    parlance_session_close(s);
    parlance_engine_destroy(e);
    return failures;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : NULL;
    const int rc = (mode && strcmp(mode, "missing") == 0) ? test_missing() : test_session(mode);
    if (rc) {
        fprintf(stderr, "test_dispatch: %d failure(s)\n", rc);
        return 1;
    }
    printf("test_dispatch: OK\n");
    return 0;
}
