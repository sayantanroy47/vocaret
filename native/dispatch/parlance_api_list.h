/* The public C API as one list, shared by the two halves of run-time SIMD
 * dispatch:
 *
 *   variant_entry.c       compiled into each engine library
 *                         (parlance-avx2, parlance-sse4): puts the functions
 *                         in a table and exports the table.
 *   parlance_dispatch.c   the loader a host links: picks the library the CPU
 *                         can run, takes its table, forwards every call.
 *
 * Every PARLANCE_API function of include/parlance.h is here exactly once, in
 * header order. native/dispatch/CMakeLists.txt fails the configure when the
 * count differs from the header, so a new API function cannot be forgotten.
 * APPEND ONLY: the loader accepts a library whose table is at least as long
 * as its own, so an older loader keeps working with a newer library.
 *
 *   X(return type, name, (parameters), (arguments), value when no library is loaded)
 *   V(name, (parameters), (arguments), statement when no library is loaded)   for void
 */
#ifndef PARLANCE_API_LIST_H
#define PARLANCE_API_LIST_H

#include "parlance.h"

#define PARLANCE_API_LIST(X, V)                                                                                         \
    X(const char *, parlance_status_string, (parlance_status status), (status), pd_status_string(status))              \
    X(const char *, parlance_last_error_message, (void), (), pd_error())                                               \
    X(uint32_t, parlance_abi_version, (void), (), PARLANCE_ABI_VERSION)                                                \
    X(const char *, parlance_version_string, (void), (), PD_VERSION)                                                   \
    X(const char *, parlance_build_info, (void), (), pd_build_info())                                                  \
    V(parlance_engine_config_init_sized, (parlance_engine_config * config, size_t struct_size), (config, struct_size), \
      pd_zero(config, struct_size, sizeof(*config)))                                                                   \
    X(parlance_status, parlance_engine_create, (const parlance_engine_config *config, parlance_engine **out_engine),   \
      (config, out_engine), pd_no_library_out((void **)out_engine))                                                    \
    V(parlance_engine_destroy, (parlance_engine * engine), (engine), (void)engine)                                     \
    X(parlance_status, parlance_engine_get_stats, (parlance_engine * engine, parlance_engine_stats *out_stats),        \
      (engine, out_stats), PARLANCE_ERR_UNSUPPORTED)                                                                   \
    V(parlance_model_config_init_sized, (parlance_model_config * config, size_t struct_size), (config, struct_size),   \
      pd_zero(config, struct_size, sizeof(*config)))                                                                   \
    X(parlance_status, parlance_engine_load_model, (parlance_engine * engine, const parlance_model_config *config),    \
      (engine, config), PARLANCE_ERR_UNSUPPORTED)                                                                      \
    X(parlance_status, parlance_engine_load_model_async,                                                               \
      (parlance_engine * engine, const parlance_model_config *config, parlance_load_fn done, void *user),              \
      (engine, config, done, user), PARLANCE_ERR_UNSUPPORTED)                                                          \
    X(parlance_status, parlance_engine_unload_model, (parlance_engine * engine, const char *id), (engine, id),         \
      PARLANCE_ERR_UNSUPPORTED)                                                                                        \
    X(parlance_status, parlance_engine_get_model_info,                                                                 \
      (parlance_engine * engine, const char *id, parlance_model_info *out_info), (engine, id, out_info),               \
      PARLANCE_ERR_UNSUPPORTED)                                                                                        \
    V(parlance_context_init_sized, (parlance_context * context, size_t struct_size), (context, struct_size),           \
      pd_zero(context, struct_size, sizeof(*context)))                                                                 \
    V(parlance_session_config_init_sized, (parlance_session_config * config, size_t struct_size),                      \
      (config, struct_size), pd_zero(config, struct_size, sizeof(*config)))                                            \
    X(parlance_status, parlance_session_open,                                                                          \
      (parlance_engine * engine, const parlance_session_config *config, parlance_session **out_session),               \
      (engine, config, out_session), pd_no_library_out((void **)out_session))                                          \
    V(parlance_session_close, (parlance_session * session), (session), (void)session)                                  \
    X(parlance_status, parlance_session_wake, (parlance_session * session), (session), PARLANCE_ERR_UNSUPPORTED)       \
    X(parlance_status, parlance_session_push_audio,                                                                    \
      (parlance_session * session, const float *samples, size_t sample_count), (session, samples, sample_count),       \
      PARLANCE_ERR_UNSUPPORTED)                                                                                        \
    X(parlance_status, parlance_session_push_audio_i16,                                                                \
      (parlance_session * session, const int16_t *samples, size_t sample_count), (session, samples, sample_count),     \
      PARLANCE_ERR_UNSUPPORTED)                                                                                        \
    X(parlance_status, parlance_session_finish, (parlance_session * session), (session), PARLANCE_ERR_UNSUPPORTED)     \
    X(parlance_status, parlance_session_reset, (parlance_session * session), (session), PARLANCE_ERR_UNSUPPORTED)      \
    X(parlance_status, parlance_session_cancel, (parlance_session * session), (session), PARLANCE_ERR_UNSUPPORTED)     \
    X(parlance_status, parlance_session_set_context, (parlance_session * session, const parlance_context *context),    \
      (session, context), PARLANCE_ERR_UNSUPPORTED)                                                                    \
    X(parlance_status, parlance_session_poll,                                                                          \
      (parlance_session * session, uint32_t timeout_ms, parlance_event **out_event), (session, timeout_ms, out_event), \
      pd_no_library_out((void **)out_event))                                                                           \
    V(parlance_event_free, (parlance_event * event), (event), (void)event)                                             \
    X(parlance_status, parlance_session_set_notify, (parlance_session * session, parlance_notify_fn fn, void *user),   \
      (session, fn, user), PARLANCE_ERR_UNSUPPORTED)                                                                   \
    X(parlance_status, parlance_session_get_level, (parlance_session * session, parlance_level *out_level),            \
      (session, out_level), PARLANCE_ERR_UNSUPPORTED)                                                                  \
    X(parlance_status, parlance_session_flush, (parlance_session * session), (session), PARLANCE_ERR_UNSUPPORTED)

/* What an engine library exports (one symbol, parlance_variant_get). */
#define PARLANCE_VARIANT_X(ret, name, params, args, fallback) ret(*name) params;
#define PARLANCE_VARIANT_V(name, params, args, fallback) void(*name) params;
typedef struct parlance_variant_table {
    uint32_t table_size;  /* sizeof(parlance_variant_table) in the library */
    uint32_t abi_version; /* PARLANCE_ABI_VERSION the library was built with */
    const char *baseline; /* the SIMD level it was compiled for: "avx2", "sse4" */
    PARLANCE_API_LIST(PARLANCE_VARIANT_X, PARLANCE_VARIANT_V)
} parlance_variant_table;

#define PARLANCE_VARIANT_SYMBOL "parlance_variant_get"
typedef const parlance_variant_table *(*parlance_variant_get_fn)(void);

#endif /* PARLANCE_API_LIST_H */
