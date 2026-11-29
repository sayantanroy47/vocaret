/* Consumer smoke test for the install tree: plain C, linked only with what
 * lib/vocaret-link.txt lists. Runs a FakeBackend session end to end and
 * one real session per model path given (e.g. a whisper and a Parakeet file). */
#include "vocaret.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int run(vocaret_engine *engine, const char *id, const char *path) {
    vocaret_model_config mc;
    vocaret_model_config_init(&mc);
    mc.id = id;
    mc.path = path;
    vocaret_status st = vocaret_engine_load_model(engine, &mc);
    if (st != VOCARET_OK) {
        fprintf(stderr, "load %s: %s: %s\n", path, vocaret_status_string(st), vocaret_last_error_message());
        return 1;
    }
    vocaret_session_config sc;
    vocaret_session_config_init(&sc);
    sc.model_id = id;
    sc.vad_mode = VOCARET_VAD_OFF;
    vocaret_session *s = NULL;
    st = vocaret_session_open(engine, &sc, &s);
    if (st != VOCARET_OK) {
        fprintf(stderr, "open: %s\n", vocaret_last_error_message());
        return 1;
    }
    static float pcm[16000 * 2];
    for (int i = 0; i < 16000 * 2; ++i) pcm[i] = 0.3f * (float)sin(2 * 3.14159265 * 220.0 * i / 16000.0);
    vocaret_session_push_audio(s, pcm, 16000 * 2);
    vocaret_session_finish(s);
    int done = 0, finals = 0;
    while (!done) {
        vocaret_event *ev = NULL;
        st = vocaret_session_poll(s, 30000, &ev);
        if (st != VOCARET_OK || !ev) {
            fprintf(stderr, "poll: %s\n", vocaret_status_string(st));
            return 1;
        }
        if (ev->kind == VOCARET_EVENT_FINAL) {
            printf("  [%s] FINAL: \"%s\"\n", id, ev->text);
            ++finals;
        }
        done = ev->kind == VOCARET_EVENT_FINISHED;
        vocaret_event_free(ev);
    }
    vocaret_session_close(s);
    return finals == 1 ? 0 : 1;
}

int main(int argc, char **argv) {
    printf("%s\n", vocaret_build_info());
    vocaret_engine_config ec;
    vocaret_engine_config_init(&ec);
    vocaret_engine *engine = NULL;
    if (vocaret_engine_create(&ec, &engine) != VOCARET_OK) return 1;
    int rc = run(engine, "fake", "fake:hello from the install tree");
    /* Each further argument is a real model (whisper and/or Parakeet). */
    for (int i = 1; rc == 0 && i < argc; ++i) {
        char id[16];
        snprintf(id, sizeof(id), "real%d", i);
        rc = run(engine, id, argv[i]);
        vocaret_model_info mi;
        memset(&mi, 0, sizeof(mi));
        mi.struct_size = sizeof(mi);
        if (rc == 0 && vocaret_engine_get_model_info(engine, id, &mi) == VOCARET_OK)
            printf("  [%s] %s backend, %s\n", id, mi.family, mi.type);
    }
    vocaret_engine_destroy(engine);
    printf(rc == 0 ? "link-check: OK\n" : "link-check: FAILED\n");
    return rc;
}
