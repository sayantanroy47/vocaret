// Internal debug API used by native/tests. Not part of vocaret.h and not a
// stable interface: it exists so tests can assert that nothing leaks.
#pragma once

#include "vocaret.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vocaret_debug_counts {
    int64_t engines;  /* live Engine objects (outlive destroy while sessions hold them) */
    int64_t sessions; /* live Session objects */
    int64_t events;   /* vocaret_event allocations not yet freed (queued or owned by the host) */
    int64_t jobs;     /* decode jobs alive */
    int64_t models;   /* loaded backend models alive */
    int64_t handles;  /* public handles (engine + session) not yet destroyed/closed */
    int64_t commits;  /* phrase commits published since process start (monotonic) */
    int64_t parked_polls; /* threads currently waiting inside vocaret_session_poll */
} vocaret_debug_counts;

void vocaret_debug_get_counts(vocaret_debug_counts *out);

/* Fault injection: the next `count` passes through `site` throw
 * std::bad_alloc inside the library (1 = publishing a decode result,
 * 2 = building a decode job in a worker, 3 = an ingest round). Site 4 makes
 * the next `count` runs of the Silero VAD fail instead. */
void vocaret_debug_inject_fault(int site, int count);

/* Elastic audio_ctx tuning for experiments/tests (whisper backend only):
 * enabled 0/1, min_ctx and margin in encoder positions (20 ms each); a
 * negative value keeps the current setting. Applies to decodes started
 * afterwards. Defaults come from the constants in backend_whisper.cpp or the
 * VOCARET_ELASTIC_* environment variables. */
void vocaret_debug_set_elastic(int enabled, int min_ctx, int margin);

/* Runs only the language-ID pre-pass of model `model_id` on 16 kHz mono PCM
 * (diagnostics; used by `vocaret-cli langid`). audio_ctx in encoder
 * positions, 0 = full context. Writes the top language (NUL-terminated, 8
 * bytes), its renormalised probability and the wall time. Returns
 * VOCARET_OK or an error status. */
vocaret_status vocaret_debug_detect_language(vocaret_engine *engine, const char *model_id, const float *pcm16k,
                                               size_t n_samples, const char *languages, int audio_ctx,
                                               char *out_lang, float *out_p, double *out_ms);

#ifdef __cplusplus
}
#endif
