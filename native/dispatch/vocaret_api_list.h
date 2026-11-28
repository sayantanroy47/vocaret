/* The public C API as one list, shared by the two halves of run-time SIMD
 * dispatch:
 *
 *   variant_entry.c       compiled into each engine library
 *                         (vocaret-avx2, vocaret-sse4): puts the functions
 *                         in a table and exports the table.
 *   vocaret_dispatch.c   the loader a host links: picks the library the CPU
 *                         can run, takes its table, forwards every call.
 *
 * Every VOCARET_API function of include/vocaret.h is here exactly once, in
 * header order. native/dispatch/CMakeLists.txt fails the configure when the
 * count differs from the header, so a new API function cannot be forgotten.
 * APPEND ONLY: the loader accepts a library whose table is at least as long
 * as its own, so an older loader keeps working with a newer library.
 *
 *   X(return type, name, (parameters), (arguments), value when no library is loaded)
 *   V(name, (parameters), (arguments), statement when no library is loaded)   for void
 */
#ifndef VOCARET_API_LIST_H
#define VOCARET_API_LIST_H

#include "vocaret.h"

#define VOCARET_API_LIST(X, V)                                                                                         \
    X(const char *, vocaret_status_string, (vocaret_status status), (status), pd_status_string(status))                \
    X(const char *, vocaret_last_error_message, (void), (), pd_error())                                                \
    X(uint32_t, vocaret_abi_version, (void), (), VOCARET_ABI_VERSION)                                                  \
    X(const char *, vocaret_version_string, (void), (), PD_VERSION)                                                    \
    X(const char *, vocaret_build_info, (void), (), pd_build_info())                                                   \
    V(vocaret_engine_config_init_sized, (vocaret_engine_config * config, size_t struct_size), (config, struct_size),   \
      pd_zero(config, struct_size, sizeof(*config)))                                                                   \
    X(vocaret_status, vocaret_engine_create, (const vocaret_engine_config *config, vocaret_engine **out_engine),       \
      (config, out_engine), pd_no_library_out((void **)out_engine))                                                    \
    V(vocaret_engine_destroy, (vocaret_engine * engine), (engine), (void)engine)                                       \
    X(vocaret_status, vocaret_engine_get_stats, (vocaret_engine * engine, vocaret_engine_stats *out_stats),            \
      (engine, out_stats), VOCARET_ERR_UNSUPPORTED)                                                                    \
    V(vocaret_model_config_init_sized, (vocaret_model_config * config, size_t struct_size), (config, struct_size),     \
      pd_zero(config, struct_size, sizeof(*config)))                                                                   \
    X(vocaret_status, vocaret_engine_load_model, (vocaret_engine * engine, const vocaret_model_config *config),        \
      (engine, config), VOCARET_ERR_UNSUPPORTED)                                                                       \
    X(vocaret_status, vocaret_engine_load_model_async,                                                                 \
      (vocaret_engine * engine, const vocaret_model_config *config, vocaret_load_fn done, void *user),                 \
      (engine, config, done, user), VOCARET_ERR_UNSUPPORTED)                                                           \
    X(vocaret_status, vocaret_engine_unload_model, (vocaret_engine * engine, const char *id), (engine, id),            \
      VOCARET_ERR_UNSUPPORTED)                                                                                         \
    X(vocaret_status, vocaret_engine_get_model_info,                                                                   \
      (vocaret_engine * engine, const char *id, vocaret_model_info *out_info), (engine, id, out_info),                 \
      VOCARET_ERR_UNSUPPORTED)                                                                                         \
    V(vocaret_context_init_sized, (vocaret_context * context, size_t struct_size), (context, struct_size),             \
      pd_zero(context, struct_size, sizeof(*context)))                                                                 \
    V(vocaret_session_config_init_sized, (vocaret_session_config * config, size_t struct_size),                        \
      (config, struct_size), pd_zero(config, struct_size, sizeof(*config)))                                            \
    X(vocaret_status, vocaret_session_open,                                                                            \
      (vocaret_engine * engine, const vocaret_session_config *config, vocaret_session **out_session),                  \
      (engine, config, out_session), pd_no_library_out((void **)out_session))                                          \
    V(vocaret_session_close, (vocaret_session * session), (session), (void)session)                                    \
    X(vocaret_status, vocaret_session_wake, (vocaret_session * session), (session), VOCARET_ERR_UNSUPPORTED)           \
    X(vocaret_status, vocaret_session_push_audio,                                                                      \
      (vocaret_session * session, const float *samples, size_t sample_count), (session, samples, sample_count),        \
      VOCARET_ERR_UNSUPPORTED)                                                                                         \
    X(vocaret_status, vocaret_session_push_audio_i16,                                                                  \
      (vocaret_session * session, const int16_t *samples, size_t sample_count), (session, samples, sample_count),      \
      VOCARET_ERR_UNSUPPORTED)                                                                                         \
    X(vocaret_status, vocaret_session_finish, (vocaret_session * session), (session), VOCARET_ERR_UNSUPPORTED)         \
    X(vocaret_status, vocaret_session_reset, (vocaret_session * session), (session), VOCARET_ERR_UNSUPPORTED)          \
    X(vocaret_status, vocaret_session_cancel, (vocaret_session * session), (session), VOCARET_ERR_UNSUPPORTED)         \
    X(vocaret_status, vocaret_session_set_context, (vocaret_session * session, const vocaret_context *context),        \
      (session, context), VOCARET_ERR_UNSUPPORTED)                                                                     \
    X(vocaret_status, vocaret_session_poll,                                                                            \
      (vocaret_session * session, uint32_t timeout_ms, vocaret_event **out_event), (session, timeout_ms, out_event),   \
      pd_no_library_out((void **)out_event))                                                                           \
    V(vocaret_event_free, (vocaret_event * event), (event), (void)event)                                               \
    X(vocaret_status, vocaret_session_set_notify, (vocaret_session * session, vocaret_notify_fn fn, void *user),       \
      (session, fn, user), VOCARET_ERR_UNSUPPORTED)                                                                    \
    X(vocaret_status, vocaret_session_get_level, (vocaret_session * session, vocaret_level *out_level),                \
      (session, out_level), VOCARET_ERR_UNSUPPORTED)                                                                   \
    X(vocaret_status, vocaret_session_flush, (vocaret_session * session), (session), VOCARET_ERR_UNSUPPORTED)

/* What an engine library exports (one symbol, vocaret_variant_get). */
#define VOCARET_VARIANT_X(ret, name, params, args, fallback) ret(*name) params;
#define VOCARET_VARIANT_V(name, params, args, fallback) void(*name) params;
typedef struct vocaret_variant_table {
    uint32_t table_size;  /* sizeof(vocaret_variant_table) in the library */
    uint32_t abi_version; /* VOCARET_ABI_VERSION the library was built with */
    const char *baseline; /* the SIMD level it was compiled for: "avx2", "sse4" */
    VOCARET_API_LIST(VOCARET_VARIANT_X, VOCARET_VARIANT_V)
} vocaret_variant_table;

#define VOCARET_VARIANT_SYMBOL "vocaret_variant_get"
typedef const vocaret_variant_table *(*vocaret_variant_get_fn)(void);

#endif /* VOCARET_API_LIST_H */
