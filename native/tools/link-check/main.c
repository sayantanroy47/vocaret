/* Consumer smoke test for the install tree: plain C, linked only with what
 * lib/parlance-link.txt lists. Runs a FakeBackend session end to end and
 * one real session per model path given (e.g. a whisper and a Parakeet file). */
#include "parlance.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int run(parlance_engine *engine, const char *id, const char *path) {
    parlance_model_config mc;
    parlance_model_config_init(&mc);
    mc.id = id;
    mc.path = path;
    parlance_status st = parlance_engine_load_model(engine, &mc);
    if (st != PARLANCE_OK) {
        fprintf(stderr, "load %s: %s: %s\n", path, parlance_status_string(st), parlance_last_error_message());
        return 1;
    }
    parlance_session_config sc;
    parlance_session_config_init(&sc);
    sc.model_id = id;
    sc.vad_mode = PARLANCE_VAD_OFF;
    parlance_session *s = NULL;
    st = parlance_session_open(engine, &sc, &s);
    if (st != PARLANCE_OK) {
        fprintf(stderr, "open: %s\n", parlance_last_error_message());
        return 1;
    }
    static float pcm[16000 * 2];
    for (int i = 0; i < 16000 * 2; ++i) pcm[i] = 0.3f * (float)sin(2 * 3.14159265 * 220.0 * i / 16000.0);
    parlance_session_push_audio(s, pcm, 16000 * 2);
    parlance_session_finish(s);
    int done = 0, finals = 0;
    while (!done) {
        parlance_event *ev = NULL;
        st = parlance_session_poll(s, 30000, &ev);
        if (st != PARLANCE_OK || !ev) {
            fprintf(stderr, "poll: %s\n", parlance_status_string(st));
            return 1;
        }
        if (ev->kind == PARLANCE_EVENT_FINAL) {
            printf("  [%s] FINAL: \"%s\"\n", id, ev->text);
            ++finals;
        }
        done = ev->kind == PARLANCE_EVENT_FINISHED;
        parlance_event_free(ev);
    }
    parlance_session_close(s);
    return finals == 1 ? 0 : 1;
}

int main(int argc, char **argv) {
    printf("%s\n", parlance_build_info());
    parlance_engine_config ec;
    parlance_engine_config_init(&ec);
    parlance_engine *engine = NULL;
    if (parlance_engine_create(&ec, &engine) != PARLANCE_OK) return 1;
    int rc = run(engine, "fake", "fake:hello from the install tree");
    /* Each further argument is a real model (whisper and/or Parakeet). */
    for (int i = 1; rc == 0 && i < argc; ++i) {
        char id[16];
        snprintf(id, sizeof(id), "real%d", i);
        rc = run(engine, id, argv[i]);
        parlance_model_info mi;
        memset(&mi, 0, sizeof(mi));
        mi.struct_size = sizeof(mi);
        if (rc == 0 && parlance_engine_get_model_info(engine, id, &mi) == PARLANCE_OK)
            printf("  [%s] %s backend, %s\n", id, mi.family, mi.type);
    }
    parlance_engine_destroy(engine);
    printf(rc == 0 ? "link-check: OK\n" : "link-check: FAILED\n");
    return rc;
}
