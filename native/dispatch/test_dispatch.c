/* Test of the dispatch loader, in plain C like a host would use it.
 *
 *   test_dispatch            the CPU's own choice must load and run a session
 *   test_dispatch <name>     with VOCARET_DISPATCH_BASELINE=<name>: that library must be the one in use
 *   test_dispatch missing    no library can be found: every call fails cleanly, nothing crashes
 */
#include "vocaret.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *vocaret_dispatch_baseline(void); /* loader extra, see vocaret_dispatch.c */

static int failures = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);   \
            ++failures;                                                                \
        }                                                                              \
    } while (0)

static int test_missing(void) {
    vocaret_engine_config ec;
    vocaret_session_config sc;
    vocaret_engine *e = (vocaret_engine *)0x1;
    vocaret_event *ev = (vocaret_event *)0x1;
    const char *msg;

    CHECK(strcmp(vocaret_dispatch_baseline(), "") == 0);
    CHECK(vocaret_abi_version() == VOCARET_ABI_VERSION);
    CHECK(strstr(vocaret_build_info(), "no engine library loaded") != NULL);
    CHECK(strcmp(vocaret_status_string(VOCARET_ERR_UNSUPPORTED), "unsupported") == 0);

    memset(&ec, 0xA5, sizeof(ec));
    vocaret_engine_config_init(&ec);
    CHECK(ec.struct_size == sizeof(ec));
    CHECK(ec.num_threads == 0 && ec.log_fn == NULL); /* zeroed, not junk */
    memset(&sc, 0xA5, sizeof(sc));
    vocaret_session_config_init(&sc);
    CHECK(sc.struct_size == sizeof(sc) && sc.model_id == NULL);

    CHECK(vocaret_engine_create(&ec, &e) == VOCARET_ERR_UNSUPPORTED);
    CHECK(e == NULL);
    msg = vocaret_last_error_message();
    CHECK(msg && strstr(msg, "no engine library could be loaded") != NULL);
    CHECK(msg && strstr(msg, "nosuch") != NULL); /* names the file it tried */
    printf("message without a library:\n%s\n", msg ? msg : "(null)");

    /* Calls on handles that cannot exist are harmless. */
    CHECK(vocaret_session_poll(NULL, 0, &ev) == VOCARET_ERR_UNSUPPORTED);
    CHECK(ev == NULL);
    CHECK(vocaret_session_push_audio(NULL, NULL, 0) == VOCARET_ERR_UNSUPPORTED);
    vocaret_event_free(NULL);
    vocaret_session_close(NULL);
    vocaret_engine_destroy(NULL);
    return failures;
}

static int test_session(const char *expect) {
    vocaret_engine_config ec;
    vocaret_model_config mc;
    vocaret_session_config sc;
    vocaret_engine *e = NULL;
    vocaret_session *s = NULL;
    static float pcm[16000 * 2];
    int i, finished = 0, finals = 0, guard = 0;
    char text[256] = "";

    printf("build info: %s\nbaseline in use: %s\n", vocaret_build_info(), vocaret_dispatch_baseline());
    CHECK(vocaret_abi_version() == VOCARET_ABI_VERSION);
    CHECK(strlen(vocaret_dispatch_baseline()) > 0);
    if (expect) CHECK(strcmp(vocaret_dispatch_baseline(), expect) == 0);

    vocaret_engine_config_init(&ec);
    ec.num_threads = 2;
    if (vocaret_engine_create(&ec, &e) != VOCARET_OK) {
        fprintf(stderr, "engine_create: %s\n", vocaret_last_error_message());
        return ++failures;
    }
    vocaret_model_config_init(&mc);
    mc.id = "m";
    mc.path = "fake:hello from the dispatched engine";
    CHECK(vocaret_engine_load_model(e, &mc) == VOCARET_OK);

    vocaret_session_config_init(&sc);
    sc.model_id = "m";
    sc.languages = "en";
    sc.vad_mode = VOCARET_VAD_ENERGY;
    CHECK(vocaret_session_open(e, &sc, &s) == VOCARET_OK);
    if (!s) {
        fprintf(stderr, "session_open: %s\n", vocaret_last_error_message());
        vocaret_engine_destroy(e);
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
    CHECK(vocaret_session_push_audio(s, pcm, 16000 * 2) == VOCARET_OK);
    CHECK(vocaret_session_finish(s) == VOCARET_OK);
    while (!finished && guard++ < 400) {
        vocaret_event *ev = NULL;
        if (vocaret_session_poll(s, 50, &ev) != VOCARET_OK) break;
        if (!ev) continue;
        if (ev->kind == VOCARET_EVENT_FINAL) {
            ++finals;
            snprintf(text, sizeof(text), "%s", ev->text);
        }
        if (ev->kind == VOCARET_EVENT_FINISHED) finished = 1;
        vocaret_event_free(ev);
    }
    printf("final: \"%s\"\n", text);
    CHECK(finished);
    CHECK(finals == 1);
    CHECK(strstr(text, "dispatched engine") != NULL);
    vocaret_session_close(s);
    vocaret_engine_destroy(e);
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
