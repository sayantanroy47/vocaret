/*
 * vocaret.h — streaming speech-to-text core for chat composers.
 *
 * C ABI over a C++ implementation. This header is the single source of truth
 * for the boundary: the Rust bindings in crates/vocaret-sys are generated
 * from it and checked in.
 *
 * ---------------------------------------------------------------------------
 * Model of use
 * ---------------------------------------------------------------------------
 *   engine  = worker threads + loaded models. One per process is normal.
 *   model   = weights loaded once under a caller-chosen id and shared by every
 *             session that names it.
 *   session = one dictation stream. The host pushes PCM it captured itself
 *             (this library never opens an audio device) and pulls events:
 *             partial text while speaking, final text at each endpoint.
 *
 * ---------------------------------------------------------------------------
 * Guarantees
 * ---------------------------------------------------------------------------
 * Threads    Every function may be called from any thread, concurrently, on
 *            the same handle. The only exclusions are stated on
 *            vocaret_engine_destroy and vocaret_session_close: a handle
 *            must not be used after, or concurrently with, its own
 *            destruction (to stop a thread blocked in poll first, use
 *            vocaret_session_wake).
 * Blocking   No function waits on inference except where its comment says
 *            "BLOCKING". vocaret_session_push_audio copies and returns.
 * Threads owned
 *            The library creates exactly: max_parallel_decodes decode workers,
 *            one ingest thread, and one short-lived loader thread per
 *            in-flight async load. Each decode uses at most num_threads
 *            compute threads. It creates no async runtime and no event loop.
 * Memory     Per session: audio is capped by max_buffered_audio_ms and
 *            max_utterance_ms, and the number of queued events by
 *            max_queued_events. The size of an event is not capped: a
 *            PARTIAL or FINAL carries the transcript of its whole generation,
 *            about 1 KB per minute of speech, while the budget counts 1 KiB
 *            per queued event. Call vocaret_session_reset between messages
 *            rather than keeping one generation open for hours. Decode
 *            scratch state is pooled per engine (max_parallel_decodes states
 *            per model), not per session. Accounted memory is checked against
 *            memory_budget_bytes at model load and session open.
 * Errors     Every fallible function returns vocaret_status. No C++ exception
 *            and no abort crosses this boundary; internal faults surface as
 *            VOCARET_ERR_INTERNAL.
 * Strings    All strings are UTF-8, NUL-terminated. Strings and arrays passed
 *            in are copied before the call returns. Strings returned inside a
 *            vocaret_event live until vocaret_event_free.
 * Versioning This header is ABI version 1 (VOCARET_ABI_VERSION), the first
 *            released layout. Compare vocaret_abi_version() with
 *            VOCARET_ABI_VERSION at startup: a different value means the
 *            library was built from an incompatible header (a breaking
 *            change), and nothing else may be called.
 *            Public structs start with struct_size and have no implicit
 *            padding (explicit reserved_ fields fill it). Fields are only
 *            ever appended; every release that appends fields adds its size
 *            to the library's table of released sizes.
 *            Input structs: always initialise with the matching
 *            vocaret_*_init function (an inline wrapper that passes the
 *            size of the struct in the caller's header), then override
 *            fields. A zero-filled struct is NOT the same as an initialised
 *            one: for partials, suppress_hallucinations, quality, gpu and
 *            log_level 0 is a real value (off / FAST / GPU_OFF / OFF), not
 *            "default"; for every other field 0 means the library default.
 *            The library accepts struct_size equal to a released size, or
 *            larger than the newest it knows (a newer caller: fields it does
 *            not know are ignored); any other size is rejected with
 *            VOCARET_ERR_INVALID_ARGUMENT.
 *            Out-structs (vocaret_level, vocaret_engine_stats,
 *            vocaret_model_info): set struct_size = sizeof before the call;
 *            the same sizes are accepted (0 is not). The library writes its
 *            own size, at most struct_size bytes, and sets struct_size to the
 *            number of bytes written. Events are allocated by the library
 *            (vocaret_event.struct_size says which fields exist).
 *            Fixed char arrays (model_info.id, model_info.type,
 *            event.language) are always NUL-terminated.
 */
#ifndef VOCARET_H
#define VOCARET_H

#include <stddef.h>
#include <stdint.h>

/* Inline helpers in this header (init wrappers). */
#if defined(__cplusplus)
#  define VOCARET_INLINE inline
#elif defined(_MSC_VER)
#  define VOCARET_INLINE static __inline
#else
#  define VOCARET_INLINE static inline
#endif

#if defined(VOCARET_SHARED)
#  if defined(_WIN32)
#    if defined(VOCARET_BUILD)
#      define VOCARET_API __declspec(dllexport)
#    else
#      define VOCARET_API __declspec(dllimport)
#    endif
#  else
#    define VOCARET_API __attribute__((visibility("default")))
#  endif
#else
#  define VOCARET_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define VOCARET_ABI_VERSION 1u
#define VOCARET_WAIT_FOREVER 0xFFFFFFFFu
#define VOCARET_LEVEL_BANDS 8

typedef struct vocaret_engine vocaret_engine;
typedef struct vocaret_session vocaret_session;

/* ------------------------------------------------------------------------ */
/* Status                                                                    */
/* ------------------------------------------------------------------------ */

typedef enum vocaret_status {
    VOCARET_OK = 0,

    /* Caller errors. */
    VOCARET_ERR_INVALID_ARGUMENT = 1,  /* NULL handle/pointer, bad struct_size, bad UTF-8 */
    VOCARET_ERR_INVALID_CONFIG = 2,    /* a config field is out of range; see last error message */
    VOCARET_ERR_INVALID_STATE = 3,     /* e.g. push_audio after finish() without reset() */
    VOCARET_ERR_UNSUPPORTED = 4,       /* e.g. language not supported by an English-only model */

    /* Models. */
    VOCARET_ERR_MODEL_NOT_FOUND = 10,  /* file does not exist or cannot be opened */
    VOCARET_ERR_MODEL_INVALID = 11,    /* not a model this build can run, or corrupt */
    VOCARET_ERR_MODEL_NOT_LOADED = 12, /* no model with that id (or still loading) */
    VOCARET_ERR_MODEL_EXISTS = 13,     /* id already in use */
    VOCARET_ERR_MODEL_IN_USE = 14,     /* unload refused: sessions still reference it */

    /* Resources. */
    VOCARET_ERR_OUT_OF_MEMORY = 20,    /* allocation failed */
    VOCARET_ERR_BUDGET_EXCEEDED = 21,  /* would exceed memory_budget_bytes */
    VOCARET_ERR_TOO_MANY_SESSIONS = 22,
    VOCARET_ERR_OVERRUN = 23,          /* push_audio: buffer full, audio rejected */

    /* Lifecycle. */
    VOCARET_ERR_CANCELLED = 30,
    VOCARET_ERR_SHUTDOWN = 31,         /* the engine was destroyed */

    /* Faults. */
    VOCARET_ERR_BACKEND = 40,          /* inference backend reported failure */
    VOCARET_ERR_INTERNAL = 41,         /* bug: caught exception or broken invariant */

    VOCARET_STATUS_FORCE_32 = 0x7fffffff
} vocaret_status;

/* Static, never NULL. */
VOCARET_API const char *vocaret_status_string(vocaret_status status);

/* Detail for the most recent failure on the calling thread ("" if none).
 * Valid until the next vocaret call on this thread. */
VOCARET_API const char *vocaret_last_error_message(void);

/* The ABI version of the library (see "Versioning" above). */
VOCARET_API uint32_t vocaret_abi_version(void);
VOCARET_API const char *vocaret_version_string(void);
/* Backend names/versions (one "backend ...;" entry per compiled-in backend),
 * SIMD and GPU features compiled in. Static. */
VOCARET_API const char *vocaret_build_info(void);

/* ------------------------------------------------------------------------ */
/* Logging                                                                   */
/* ------------------------------------------------------------------------ */

typedef enum vocaret_log_level {
    VOCARET_LOG_OFF = 0,
    VOCARET_LOG_ERROR = 1,
    VOCARET_LOG_WARN = 2,
    VOCARET_LOG_INFO = 3,
    VOCARET_LOG_DEBUG = 4,
    VOCARET_LOG_LEVEL_FORCE_32 = 0x7fffffff
} vocaret_log_level;

/* Called from library threads. Must not call back into vocaret. The message
 * is only valid during the call. Never called after vocaret_engine_destroy
 * returns. The library writes nothing to stdout/stderr itself.
 * May be called concurrently from several threads (and, during
 * vocaret_engine_load_model, on the caller's thread); no library lock is
 * held while it runs, so a slow callback slows only the thread logging. */
typedef void (*vocaret_log_fn)(void *user, vocaret_log_level level, const char *message);

/* ------------------------------------------------------------------------ */
/* Engine                                                                    */
/* ------------------------------------------------------------------------ */

typedef enum vocaret_gpu_mode {
    VOCARET_GPU_OFF = 0,
    VOCARET_GPU_AUTO = 1, /* use a GPU backend if this build has one and a device works */
    VOCARET_GPU_MODE_FORCE_32 = 0x7fffffff
} vocaret_gpu_mode;

typedef struct vocaret_engine_config {
    uint32_t struct_size;
    /* Compute threads per decode. 0 = the physical core count, at most 8; on
     * a CPU with performance and efficiency cores, the performance cores
     * alone when they are at least half of that (6P+8E: 6 threads; 2P+8E: 8).
     * Max 64. Decoding scales with cores (a 10 s utterance: about 1.0 s on 4
     * threads, 0.6 s on 8, on an 8-core desktop CPU). When other work
     * competes for the cores a decode slows down in proportion; lower this
     * to leave cores free for the host. */
    uint32_t num_threads;
    /* Decode worker threads, i.e. how many sessions decode at once. 0 = 1. Max 8.
     * Worst-case compute threads = num_threads * max_parallel_decodes. */
    uint32_t max_parallel_decodes;
    /* Open sessions allowed at once. 0 = 16. Max 4096. */
    uint32_t max_sessions;
    /* Cap on accounted memory (weights + decode states + session buffers).
     * 0 = unlimited. */
    uint64_t memory_budget_bytes;
    int32_t gpu;        /* vocaret_gpu_mode. *_init: GPU_AUTO; 0 here is GPU_OFF, not "default" */
    int32_t gpu_device; /* device index for GPU_AUTO */
    /* Optional Silero VAD model file (ggml) that replaces the built-in one.
     * NULL = the Silero model compiled into the library (builds without the
     * whisper.cpp tree have none and use the energy VAD). */
    const char *vad_model_path;
    vocaret_log_fn log_fn; /* NULL = no logging */
    void *log_user;
    int32_t log_level; /* vocaret_log_level. *_init: WARN; 0 here is OFF, not "default" */
    uint32_t reserved_;
} vocaret_engine_config;

/* Writes the defaults into at most struct_size bytes of *config and sets
 * config->struct_size = struct_size. Use the inline wrapper below. */
VOCARET_API void vocaret_engine_config_init_sized(vocaret_engine_config *config, size_t struct_size);
VOCARET_INLINE void vocaret_engine_config_init(vocaret_engine_config *config) {
    vocaret_engine_config_init_sized(config, sizeof(*config));
}

/* Starts the worker threads. Does not load any model. */
VOCARET_API vocaret_status vocaret_engine_create(const vocaret_engine_config *config,
                                                    vocaret_engine **out_engine);

/* BLOCKING (bounded): aborts in-flight decodes and joins the library's
 * threads. Sessions and events that outlive the engine stay valid to call and
 * must still be closed/freed; their operations return VOCARET_ERR_SHUTDOWN.
 * Must not be called concurrently with itself or from a library callback. */
VOCARET_API void vocaret_engine_destroy(vocaret_engine *engine);

typedef struct vocaret_engine_stats {
    uint32_t struct_size;
    uint32_t sessions_open;
    uint32_t models_loaded;
    uint32_t decodes_queued;       /* sessions waiting for a decode worker now */
    uint64_t memory_bytes;         /* accounted memory in use */
    uint64_t memory_budget_bytes;  /* 0 = unlimited */
    uint64_t decodes_total;
    uint64_t partial_decodes_skipped; /* coalesced because newer audio superseded them */
    uint64_t audio_ms_total;       /* audio decoded into finals */
    uint64_t decode_ms_total;      /* wall time spent in the backend */
} vocaret_engine_stats;

VOCARET_API vocaret_status vocaret_engine_get_stats(vocaret_engine *engine,
                                                       vocaret_engine_stats *out_stats);

/* ------------------------------------------------------------------------ */
/* Models                                                                    */
/* ------------------------------------------------------------------------ */

#define VOCARET_MODEL_FLAG_WARMUP 0x1u /* run a short dummy decode after load */

typedef struct vocaret_model_config {
    uint32_t struct_size;
    uint32_t flags;   /* VOCARET_MODEL_FLAG_* */
    const char *id;   /* caller-chosen, 1..63 bytes, unique within the engine */
    const char *path; /* model file */
} vocaret_model_config;

/* Writes the defaults into at most struct_size bytes of *config and sets
 * config->struct_size = struct_size. Use the inline wrapper below. */
VOCARET_API void vocaret_model_config_init_sized(vocaret_model_config *config, size_t struct_size);
VOCARET_INLINE void vocaret_model_config_init(vocaret_model_config *config) {
    vocaret_model_config_init_sized(config, sizeof(*config));
}

/* BLOCKING: reads the file and builds the weights (seconds for large models).
 * On success the model stays loaded under config->id until unloaded or the
 * engine is destroyed. */
VOCARET_API vocaret_status vocaret_engine_load_model(vocaret_engine *engine,
                                                        const vocaret_model_config *config);

/* Invoked exactly once, on a library thread, when an async load settles.
 * model_id/message are only valid during the call. Must not call
 * vocaret_engine_destroy. */
typedef void (*vocaret_load_fn)(void *user, const char *model_id, vocaret_status status,
                                 const char *message);

/* Non-blocking variant. If this returns VOCARET_OK, `done` will be called
 * exactly once (also on engine destroy, with VOCARET_ERR_SHUTDOWN). If it
 * returns an error, `done` is never called.
 * `done` may run before load_model_async returns (e.g. fake: models), always
 * on the loader thread, never on the caller's thread. */
VOCARET_API vocaret_status vocaret_engine_load_model_async(vocaret_engine *engine,
                                                              const vocaret_model_config *config,
                                                              vocaret_load_fn done, void *user);

/* Fails with VOCARET_ERR_MODEL_IN_USE while sessions reference the model. */
VOCARET_API vocaret_status vocaret_engine_unload_model(vocaret_engine *engine, const char *id);

typedef struct vocaret_model_info {
    uint32_t struct_size;
    int32_t multilingual;       /* 0 = English-only */
    uint64_t file_bytes;
    uint64_t memory_bytes;      /* accounted: weights + pooled decode states */
    uint32_t audio_layers;
    uint32_t text_layers;
    uint32_t vocab_size;
    uint32_t load_ms;
    char id[64];
    char type[32];              /* e.g. "parakeet-tdt-0.6b-v3", "large-v3-turbo" */

    /* ---- Appended fields. Callers built against an older header pass a
     * smaller struct_size and simply do not receive them. ---- */
    char family[16];            /* backend: "parakeet", "whisper" or "fake" */
    uint32_t capabilities;      /* VOCARET_MODEL_CAP_* */
    uint32_t reserved_;         /* explicit padding; 0 */
} vocaret_model_info;

/* What a model's backend can do (vocaret_model_info.capabilities). */
#define VOCARET_MODEL_CAP_LANGUAGE_SELECT 0x1u /* decoding follows the session's language choice */
#define VOCARET_MODEL_CAP_LANGUAGE_DETECT 0x2u /* language identified from audio; else estimated from the text */
#define VOCARET_MODEL_CAP_PROMPT          0x4u /* preceding_text and the vocabulary glossary are used as a prompt */
#define VOCARET_MODEL_CAP_VOCAB_BIAS      0x8u /* the vocabulary biases the decoder (vocabulary_boost applies) */

VOCARET_API vocaret_status vocaret_engine_get_model_info(vocaret_engine *engine, const char *id,
                                                            vocaret_model_info *out_info);

/* ------------------------------------------------------------------------ */
/* Sessions                                                                  */
/* ------------------------------------------------------------------------ */

typedef enum vocaret_vad_mode {
    VOCARET_VAD_AUTO = 0,   /* Silero (built in, or vad_model_path); energy only where no Silero exists */
    VOCARET_VAD_ENERGY = 1,
    VOCARET_VAD_SILERO = 2, /* error at open only in builds without a Silero model */
    /* No endpointing: everything pushed until finish() or flush() is one
     * utterance (push-to-talk). Still cut at max_utterance_ms. */
    VOCARET_VAD_OFF = 3,
    VOCARET_VAD_MODE_FORCE_32 = 0x7fffffff
} vocaret_vad_mode;

typedef enum vocaret_quality {
    VOCARET_QUALITY_FAST = 0,     /* greedy everywhere */
    VOCARET_QUALITY_BALANCED = 1, /* greedy partials; finals re-decoded when confidence is low */
    VOCARET_QUALITY_ACCURATE = 2, /* greedy partials; beam search finals */
    VOCARET_QUALITY_FORCE_32 = 0x7fffffff
} vocaret_quality;

typedef enum vocaret_overrun_policy {
    VOCARET_OVERRUN_REJECT = 0,      /* push_audio returns VOCARET_ERR_OVERRUN, nothing is taken */
    VOCARET_OVERRUN_DROP_OLDEST = 1, /* oldest unprocessed audio is discarded, an OVERRUN event is queued */
    VOCARET_OVERRUN_POLICY_FORCE_32 = 0x7fffffff
} vocaret_overrun_policy;

/* What the host knows that the recogniser does not. Cheap to replace between
 * utterances with vocaret_session_set_context. */
typedef struct vocaret_context {
    uint32_t struct_size;
    uint32_t vocabulary_count;
    /* Text immediately before the caret (the draft so far). Used to condition
     * the decoder; only the tail that fits the prompt budget is used (at most
     * the last 2048 bytes are kept). */
    const char *preceding_text;
    /* Terms the user is likely to say: identifiers, file names, product names,
     * people. Written as they should appear in the output. At most 1000 terms
     * of at most 256 bytes each. */
    const char *const *vocabulary;
    /* Logit boost for tokens that continue a vocabulary term.
     * 0 = default (2.0), negative = prompt-only biasing, no logit boost.
     * At most 20. */
    float vocabulary_boost;
    uint32_t reserved_;
} vocaret_context;

/* Writes the defaults into at most struct_size bytes of *context and sets
 * context->struct_size = struct_size. Use the inline wrapper below. */
VOCARET_API void vocaret_context_init_sized(vocaret_context *context, size_t struct_size);
VOCARET_INLINE void vocaret_context_init(vocaret_context *context) {
    vocaret_context_init_sized(context, sizeof(*context));
}

typedef struct vocaret_session_config {
    uint32_t struct_size;
    uint32_t input_sample_rate; /* Hz, mono. 8000..192000. 0 = 16000 */
    const char *model_id;
    /* Comma-separated ISO-639-1 allow-list, e.g. "en,de". One entry pins the
     * language. Several entries enable per-utterance language choice
     * restricted to this set. NULL/"" = "en". A code that is not an
     * ISO-639-1 language code the library knows ("zz") -> VOCARET_ERR_
     * INVALID_CONFIG at open; a known code the model(s) cannot transcribe
     * (e.g. "ja" with Parakeet, any non-"en" code with an English-only
     * Whisper model) -> VOCARET_ERR_UNSUPPORTED. Models without
     * VOCARET_MODEL_CAP_LANGUAGE_SELECT (Parakeet) transcribe whatever is
     * spoken: there the list only restricts the language reported in events.
     * One entry is reported as is; with several it is estimated from the
     * decoded text (language_confidence <= 0.9; when the text is
     * inconclusive the previous utterance's language is kept, with
     * language_confidence 0). */
    const char *languages;
    /* Starting assumption when several languages are allowed. NULL = first. */
    const char *initial_language;

    int32_t partials;             /* *_init: 1. 0 = finals only (a real value, not "default") */
    uint32_t partial_interval_ms; /* minimum gap between partial decodes. 0 = 300. Range 50..10000 */
    uint32_t endpoint_silence_ms; /* trailing silence that ends an utterance. 0 = 650. Range 100..10000 */
    uint32_t min_speech_ms;       /* shorter bursts are ignored. 0 = 160. Range 20..5000 */
    uint32_t pre_roll_ms;         /* audio kept before speech onset. 0 = 240. Range 1..2000 */
    /* Longest stretch of audio decoded at once. When the current phrase
     * reaches it, it is committed at the quietest recent point and the
     * utterance continues (no utterance split). */
    uint32_t max_utterance_ms;    /* forced cut. 0 = 24000. Range 2000..28000 */
    int32_t vad_mode;             /* vocaret_vad_mode */
    float vad_threshold;          /* speech probability, below 1. 0 = default (0.5) */

    int32_t quality;              /* vocaret_quality. *_init: BALANCED; 0 here is FAST, not "default" */
    int32_t word_details;         /* 1 = fill vocaret_event.words on finals */
    int32_t suppress_hallucinations; /* *_init: 1. 0 = guard off (a real value, not "default") */

    /* "Unprocessed" = pushed but not yet consumed by the ingest thread; it
     * normally drains in milliseconds and backs up only while the session
     * is paused (full event queue, or an utterance waiting on a decode). */
    uint32_t max_buffered_audio_ms; /* unprocessed input cap. 0 = 30000. Range 100..600000 */
    /* REJECT is all-or-nothing: a chunk that does not fit in the remaining
     * space (including one larger than max_buffered_audio_ms) returns
     * VOCARET_ERR_OVERRUN and nothing is taken. */
    int32_t overrun_policy;         /* vocaret_overrun_policy */
    /* Queue full: FINAL and terminal events are never dropped; decoding for
     * the session pauses until the host polls. OVERRUN and ERROR events
     * coalesce in place (dropped_ms accumulates, the latest error is kept). */
    uint32_t max_queued_events;     /* 0 = 64. Range 8..65536 */

    vocaret_context context;

    /* ---- Appended fields. A caller built against an older header passes a
     * smaller struct_size; fields beyond it take their defaults. ---- */

    /* Model for PARTIAL decodes ("draft"); NULL or "" = model_id. Every
     * decode that produces committed or FINAL text uses model_id. Both models
     * must support the languages allow-list and are referenced by the
     * session (unload -> VOCARET_ERR_MODEL_IN_USE). */
    const char *partial_model_id;
    /* Incremental finalisation (opt-in): while the user keeps speaking, a
     * pause of at least commit_pause_ms (shorter than endpoint_silence_ms)
     * after at least commit_min_speech_ms of speech commits the phrase before
     * it: the phrase is decoded with model_id at final quality in the
     * background, its text becomes settled and the prompt for what follows,
     * and at the endpoint only the last phrase remains to decode. Still one
     * FINAL per utterance. This shortens the time to the FINAL of long
     * utterances on large models but costs accuracy (each phrase is decoded
     * without the audio before its cut). 0 or VOCARET_COMMIT_OFF = no pause
     * commits (default; the max_utterance_ms cut still commits). Enabled by
     * an explicit value in 100 .. endpoint_silence_ms - 1 (300 is a good
     * start). */
    uint32_t commit_pause_ms;
    /* Speech required in the current phrase before a pause may commit it.
     * 0 = default (2000). Range 500..20000. */
    uint32_t commit_min_speech_ms;

    /* Cleanup ("polish") stage, VOCARET_CLEANUP_* bits: rule-based edits of
     * the text, language-aware for English and German. 0 = default
     * (VOCARET_CLEANUP_DEFAULT: FILLERS | REPEATS | HYGIENE |
     * SELF_CORRECTION | SPOKEN_SYMBOLS | COMMANDS; COMMANDS reports a
     * sentence such as "Send it." as a command instead of text, so a host
     * that does not apply commands should pass the other bits only);
     * VOCARET_CLEANUP_OFF = none. FINAL
     * events get every enabled rule, PARTIALs only FILLERS, HYGIENE and
     * SPOKEN_PUNCTUATION (rules that never change settled text). The event's
     * `text` is the cleaned text, `verbatim_text` the decoder's; removed words
     * stay in `words` with VOCARET_WORD_FLAG_REMOVED. */
    uint32_t cleanup;
    /* Endpoint silence while the utterance's latest decode does not end a
     * sentence (no ".", "?" or "!" at its end): a thinking pause inside a
     * sentence then does not end the utterance. With sentence punctuation
     * endpoint_silence_ms applies. Needs partials (or the speculative final's
     * text) to know; without any decode text endpoint_silence_ms applies.
     * 0 = default (1000, or endpoint_silence_ms when that is longer);
     * VOCARET_ENDPOINT_OPEN_OFF = always endpoint_silence_ms. Range
     * endpoint_silence_ms..10000. */
    uint32_t endpoint_open_silence_ms;
} vocaret_session_config;

#define VOCARET_COMMIT_OFF 0xFFFFFFFFu

/* vocaret_session_config.cleanup */
#define VOCARET_CLEANUP_FILLERS            0x01u /* uh, um, erm, hmm, mhm; äh, ähm, öh, öhm, hm (German "um"/"er" are kept) */
#define VOCARET_CLEANUP_REPEATS            0x02u /* stutters/restarts: "I I think", "we should we should go"; "very very" stays */
#define VOCARET_CLEANUP_HYGIENE            0x04u /* punctuation and sentence-start capitals after removals */
#define VOCARET_CLEANUP_SELF_CORRECTION    0x08u /* "to Tom, no wait, to Jerry" -> "to Jerry"; "30 seconds, sorry, 60
                                                     seconds"; "ich meine". A correction spoken as its own
                                                     utterance rewrites the previous FINAL (VOCARET_JOIN_REPLACE) */
#define VOCARET_CLEANUP_SPOKEN_PUNCTUATION 0x10u /* opt-in: "comma", "new line"; "Komma", "neue Zeile" */
#define VOCARET_CLEANUP_NUMBERS            0x20u /* opt-in: number words to digits, "percent"/"Prozent" -> "%" */
#define VOCARET_CLEANUP_SPOKEN_SYMBOLS     0x40u /* "src slash app dot tsx" -> "src/app.tsx", "dash dash watch" ->
                                                     "--watch", "dash m" -> "-m", "slash compact" -> "/compact" */
#define VOCARET_CLEANUP_COMMANDS          0x80u /* voice commands spoken as a sentence of their own ("Replace X with Y.",
                                                     "New line.", "Make that a list.", "Send it.") are reported in
                                                     vocaret_event.command instead of being dictated; "new line" /
                                                     "new paragraph" / "bullet point" between sentences format the text */
#define VOCARET_CLEANUP_DEFAULT            0xCFu /* fillers, repeats, hygiene, self-correction, spoken symbols, commands */
#define VOCARET_CLEANUP_OFF                0x80000000u

#define VOCARET_ENDPOINT_OPEN_OFF 0xFFFFFFFFu

/* Also initialises the nested `context` (as vocaret_context_init does). At
 * open, a nested context with struct_size 0 is treated as default/empty. */
/* Writes the defaults into at most struct_size bytes of *config and sets
 * config->struct_size = struct_size. Use the inline wrapper below. */
VOCARET_API void vocaret_session_config_init_sized(vocaret_session_config *config, size_t struct_size);
VOCARET_INLINE void vocaret_session_config_init(vocaret_session_config *config) {
    vocaret_session_config_init_sized(config, sizeof(*config));
}

VOCARET_API vocaret_status vocaret_session_open(vocaret_engine *engine,
                                                   const vocaret_session_config *config,
                                                   vocaret_session **out_session);

/* Non-blocking. Aborts any in-flight decode for this session and releases the
 * handle. Pending events are discarded. After this returns the notify
 * callback will not run again. The handle must not be used afterwards, and
 * close must not run concurrently with any other call on the same handle
 * (it frees the handle: a thread entering poll at that moment would use
 * freed memory). A host with a polling thread shuts down with
 * vocaret_session_wake, then joins that thread, then calls close. (As a
 * best effort close also wakes a poll that is already parked, which then
 * returns VOCARET_ERR_CANCELLED; do not rely on it.) May be called from
 * inside this session's own notify hook. NULL is a no-op. */
VOCARET_API void vocaret_session_close(vocaret_session *session);

/* Non-blocking, never frees anything, callable from any thread at any time
 * before close. Sticky: every thread blocked in vocaret_session_poll on this
 * session returns VOCARET_ERR_CANCELLED with *out_event == NULL, and so does
 * every later poll (queued events are no longer delivered). Fires the notify
 * hook once so async hosts wake up. Calling it again is a no-op. The session
 * stays valid for close (and for calls other than poll). */
VOCARET_API vocaret_status vocaret_session_wake(vocaret_session *session);

/* Append mono PCM at input_sample_rate. Copies and returns; never waits on
 * inference. Any chunk size. Float samples are expected in [-1, 1].
 * Push from one thread at a time: concurrent pushes on one session are safe
 * but their audio interleaves in blocks. A push that runs at the same time as
 * finish, reset or cancel on another thread may be taken in part (the blocks
 * copied before that call took effect); the status it returns then describes
 * the rest. */
VOCARET_API vocaret_status vocaret_session_push_audio(vocaret_session *session,
                                                         const float *samples, size_t sample_count);
VOCARET_API vocaret_status vocaret_session_push_audio_i16(vocaret_session *session,
                                                             const int16_t *samples,
                                                             size_t sample_count);

/* No more audio is coming. Whatever was pushed is transcribed, the remaining
 * FINAL events are queued, then one FINISHED event. Non-blocking.
 * Afterwards push_audio fails with VOCARET_ERR_INVALID_STATE until reset. */
VOCARET_API vocaret_status vocaret_session_finish(vocaret_session *session);

/* "Final now": what has been pushed so far is all there is to the utterance
 * in progress. For a push-to-talk key release or a send button, where waiting
 * for the endpoint silence only adds delay.
 *
 * The audio pushed before the call is processed to its end, and an utterance
 * in progress there ends at that point: SPEECH_END, then its FINAL, without
 * the endpoint_silence_ms wait. Every call is answered by one FLUSHED event,
 * queued after the FINAL of every utterance in that audio; it also comes
 * when nothing was being said, so a host can always wait for it.
 *
 * The session keeps listening. Audio pushed after the call starts a new
 * utterance in the same generation: the transcript, the utterance ids, the
 * language and the context carried between utterances all continue, which
 * finish followed by reset would discard.
 *
 * Non-blocking. VOCARET_ERR_INVALID_STATE after finish or cancel (until
 * reset). VOCARET_ERR_OVERRUN while 16 earlier calls are unanswered (poll
 * their FLUSHED events). reset and cancel discard pending flushes: no
 * FLUSHED comes for them. Speech too short to have started an utterance
 * (min_speech_ms) is dropped, as at finish. */
VOCARET_API vocaret_status vocaret_session_flush(vocaret_session *session);

/* Start over on the same session and config: buffered audio, in-flight work
 * and queued events are discarded, `generation` increments, state returns to
 * LISTENING. Valid in every state. Non-blocking. */
VOCARET_API vocaret_status vocaret_session_reset(vocaret_session *session);

/* Stop now and keep nothing: in-flight work is aborted, buffered audio and
 * queued events are discarded, one CANCELLED event is queued. Further audio
 * is refused until reset. Non-blocking. Idempotent. */
VOCARET_API vocaret_status vocaret_session_cancel(vocaret_session *session);

/* Replace the context. Takes effect from the next decode. Non-blocking. */
VOCARET_API vocaret_status vocaret_session_set_context(vocaret_session *session,
                                                          const vocaret_context *context);

/* ------------------------------------------------------------------------ */
/* Events                                                                    */
/* ------------------------------------------------------------------------ */

typedef enum vocaret_event_kind {
    VOCARET_EVENT_SPEECH_START = 1, /* an utterance began */
    /* Hypothesis for the utterance in progress. `text` replaces the previous
     * partial of the same utterance_id. The first stable_bytes of `text` are
     * settled and will not change in later partials. At most one undelivered
     * PARTIAL is kept per session: a newer one replaces it. */
    VOCARET_EVENT_PARTIAL = 2,
    VOCARET_EVENT_SPEECH_END = 3,   /* endpoint detected; the FINAL is being decoded */
    /* The utterance is done. `text` is authoritative; an empty text means the
     * utterance was rejected (noise, hallucination guard). */
    VOCARET_EVENT_FINAL = 4,
    VOCARET_EVENT_FINISHED = 5,     /* finish() fully drained */
    VOCARET_EVENT_CANCELLED = 6,    /* cancel() took effect */
    VOCARET_EVENT_OVERRUN = 7,      /* audio was dropped; dropped_ms says how much */
    VOCARET_EVENT_ERROR = 8,        /* `status` + `message`; the session stays usable unless status is SHUTDOWN */
    /* Answers one vocaret_session_flush call: the FINAL of every utterance in
     * the audio pushed before that call has been queued before this event. */
    VOCARET_EVENT_FLUSHED = 9,
    VOCARET_EVENT_KIND_FORCE_32 = 0x7fffffff
} vocaret_event_kind;

#define VOCARET_WORD_FLAG_VOCABULARY 0x1u /* matched a context vocabulary term */
#define VOCARET_WORD_FLAG_UNCERTAIN 0x2u  /* low confidence, or undecodable bytes were dropped from its text */
#define VOCARET_WORD_FLAG_REMOVED 0x4u    /* removed by the cleanup stage: not in `text` (a UI may offer to restore it) */

typedef struct vocaret_word {
    const char *text;
    /* Relative to the session's audio clock: the audio taken in since open or
     * the last reset. The clock is 32-bit milliseconds, so one generation
     * that takes in more than about 24 days of audio reports wrong times
     * after that; reset the session before then. */
    uint32_t start_ms;
    uint32_t end_ms;
    float confidence;  /* 0..1 */
    uint32_t flags;    /* VOCARET_WORD_FLAG_* */
} vocaret_word;

typedef struct vocaret_event {
    uint32_t struct_size;
    int32_t kind;          /* vocaret_event_kind */
    uint64_t sequence;     /* strictly increasing per session */
    uint32_t generation;   /* increments on reset(); starts at 0 */
    uint32_t utterance_id; /* increments per utterance within a generation; the first is 1 */

    /* PARTIAL, FINAL. Never NULL ("" when not applicable). No leading or
     * trailing whitespace. */
    const char *text;
    /* PARTIAL: length in bytes of the prefix of `text` that later PARTIALs of
     * this utterance keep (always on a UTF-8 character boundary); the FINAL
     * may still change it. FINAL: strlen(text). */
    uint32_t stable_bytes;
    uint32_t word_count;
    const vocaret_word *words; /* FINAL with word_details, else NULL */

    char language[8];      /* ISO-639-1 used for this utterance, "" if n/a */
    float language_confidence;
    float confidence;      /* FINAL: mean word confidence, 0..1 */

    uint32_t audio_start_ms; /* utterance span on the session's audio clock */
    uint32_t audio_end_ms;
    uint32_t decode_ms;      /* backend wall time for this result */
    uint32_t latency_ms;     /* FINAL: endpoint detected -> event queued */
    uint32_t dropped_ms;     /* OVERRUN */

    int32_t status;          /* ERROR: vocaret_status */
    const char *message;     /* ERROR: detail. Never NULL */

    /* ---- Appended fields. A host built against an older header simply
     * does not read them (struct_size tells which fields exist). ---- */
    /* PARTIAL, FINAL: the decoder's text before the cleanup stage (equal to
     * `text` when cleanup is off or changed nothing). Never NULL. */
    const char *verbatim_text;
    /* FINAL only (0 on other kinds): how `text` attaches to the previous
     * non-empty FINAL of this generation (VOCARET_JOIN_*); VOCARET_JOIN_NONE
     * when this FINAL has no text. */
    uint32_t join;
    /* PARTIAL, FINAL: bytes of `transcript` that no later event of this
     * generation changes. They cover finished utterances only, up to (not
     * including) the closing punctuation of the last FINAL, which the next
     * FINAL may still replace. With VOCARET_CLEANUP_SELF_CORRECTION they stop
     * before the last FINAL instead (and its separator): the next FINAL may
     * correct it (VOCARET_JOIN_REPLACE). Never the separator before the live PARTIAL
     * and never the utterance in progress (its FINAL may still rewrite even
     * words that PARTIAL stable_bytes reported settled: the FINAL-only
     * cleanup rules, or a rejected utterance). */
    uint32_t transcript_stable_bytes;
    /* PARTIAL, FINAL: the running transcript of this generation (the take
     * since open or the last reset): every non-empty FINAL, joined, with the
     * sentence end of a FINAL that the next one turned out to continue
     * replaced by what the model wrote there in context, then the live
     * PARTIAL. A host can display this and do no string surgery. Never NULL
     * ("" for other kinds). */
    const char *transcript;

    /* FINAL only: a voice command spoken as the last sentence of the
     * utterance (VOCARET_COMMAND_*), 0 = none. Its words are not in `text`
     * or `transcript` (they stay in `words`, flagged REMOVED). The host first
     * inserts `text` (if any), then applies the command to its draft: the
     * engine does not know the draft. Needs VOCARET_CLEANUP_COMMANDS. */
    uint32_t command;
    uint32_t reserved_cmd_;
    /* REPLACE, DELETE: the words to find in the draft, as spoken ("use
     * state" for useState; match loosely). "" otherwise. Never NULL. */
    const char *command_target;
    /* REPLACE: the new words. "" otherwise. Never NULL. */
    const char *command_replacement;
    /* The command sentence as spoken ("Remove the feature flag."). A host
     * that cannot apply a REPLACE or DELETE (its target is not in the
     * draft) should dictate this instead. "" when there is no command. */
    const char *command_said;
    /* FINAL with word_details: word_count entries, NULL for most words. Where
     * a stage rewrote a word, what was heard there: a vocabulary correction
     * ("readies" for Redis), spoken symbols ("source slash app" for
     * source/app), or a self-correction (the words it replaced, ending with
     * this one). A UI can offer it as a one-click alternative. NULL when
     * there are no words. */
    const char *const *word_originals;
} vocaret_event;

/* vocaret_event.command */
#define VOCARET_COMMAND_NONE                 0u
#define VOCARET_COMMAND_NEW_LINE             1u  /* "New line." */
#define VOCARET_COMMAND_NEW_PARAGRAPH        2u  /* "New paragraph." */
#define VOCARET_COMMAND_UNDO                 3u  /* "Scratch that." / "Undo." as a whole utterance: undo the previous dictation */
#define VOCARET_COMMAND_REPLACE              4u  /* "Replace <target> with <replacement>." / "Change X to Y." */
#define VOCARET_COMMAND_DELETE               5u  /* "Delete <target>." */
#define VOCARET_COMMAND_DELETE_LAST_WORD     6u  /* "Delete the last word." */
#define VOCARET_COMMAND_DELETE_LAST_SENTENCE 7u  /* "Delete the last sentence." */
#define VOCARET_COMMAND_BULLET_LIST          8u  /* "Make that a list." / "Make that a bulleted list." */
#define VOCARET_COMMAND_NUMBERED_LIST        9u  /* "Make that a numbered list." */
#define VOCARET_COMMAND_SEND                 10u /* "Send it." */
#define VOCARET_COMMAND_CLEAR                11u /* "Clear everything." */

/* vocaret_event.join */
#define VOCARET_JOIN_FIRST    0u /* first FINAL with text in this generation */
#define VOCARET_JOIN_SENTENCE 1u /* starts a new sentence after the previous FINAL */
#define VOCARET_JOIN_CONTINUE 2u /* continues the previous FINAL's sentence; that FINAL's closing
                                     ".", "?" or "!" was a pause, not a sentence end (the transcript
                                     has the corrected punctuation) */
#define VOCARET_JOIN_NONE     3u /* a FINAL without text: nothing joins (the transcript is unchanged) */
#define VOCARET_JOIN_REPLACE  4u /* this FINAL replaces the previous FINAL's text: the user corrected it in
                                     a new utterance ("…to Redis." <pause> "No wait, Postgres."). `text` is
                                     the corrected whole, `words` (with word_details) cover both utterances */

/* Take the next event.
 *   timeout_ms == 0                     never waits
 *   timeout_ms == VOCARET_WAIT_FOREVER BLOCKING until an event, close or shutdown
 *   otherwise                           BLOCKING up to timeout_ms
 * Returns VOCARET_OK with *out_event == NULL when nothing arrived in time.
 * The caller owns a returned event and must vocaret_event_free it.
 * After vocaret_session_wake (from any thread) this returns
 * VOCARET_ERR_CANCELLED with *out_event == NULL, now and on every later call;
 * that is how a host stops a polling thread before closing the session.
 * After engine destroy, events already queued are still delivered (OK);
 * once the queue is empty it returns VOCARET_ERR_SHUTDOWN. */
VOCARET_API vocaret_status vocaret_session_poll(vocaret_session *session, uint32_t timeout_ms,
                                                   vocaret_event **out_event);

/* Safe from any thread, with or without a live session/engine. NULL is a no-op. */
VOCARET_API void vocaret_event_free(vocaret_event *event);

/* Wake-up hook for async hosts. `fn` is called from a library thread when the
 * event queue goes from empty to non-empty. It must return quickly and must
 * not call vocaret functions; typically it wakes a task that then polls with
 * timeout 0. fn == NULL removes the hook. When this returns, the previous
 * hook is not running and will never run again. If events are already queued
 * when a hook is installed, it is called once immediately.
 * That immediate call may run on the caller's thread inside set_notify, and
 * so do the calls made by vocaret_session_cancel and vocaret_session_wake:
 * do not call those while holding a lock the hook takes. Hooks are never
 * invoked while holding a lock that poll/push need.
 * On engine destroy each live session's hook is called once, so async hosts
 * wake and see VOCARET_ERR_SHUTDOWN from poll. The "never runs again"
 * guarantee also holds when set_notify or close returns/runs after shutdown.
 * The hook may call vocaret_session_set_notify(session, NULL, ...) and
 * vocaret_session_close on its own session (e.g. a waker dropping the last
 * reference); that does not wait for the running invocation, which is the
 * last one. It must not call any other vocaret function. */
typedef void (*vocaret_notify_fn)(void *user);
VOCARET_API vocaret_status vocaret_session_set_notify(vocaret_session *session,
                                                         vocaret_notify_fn fn, void *user);

/* ------------------------------------------------------------------------ */
/* Live level (for microphone UI)                                            */
/* ------------------------------------------------------------------------ */

typedef enum vocaret_session_state {
    VOCARET_STATE_LISTENING = 0,  /* open, no speech right now */
    VOCARET_STATE_SPEECH = 1,     /* inside an utterance */
    VOCARET_STATE_FINALIZING = 2, /* endpoint reached or finish() called, decoding the tail */
    VOCARET_STATE_FINISHED = 3,
    VOCARET_STATE_CANCELLED = 4,
    VOCARET_STATE_FORCE_32 = 0x7fffffff
} vocaret_session_state;

typedef struct vocaret_level {
    uint32_t struct_size;
    int32_t state;      /* vocaret_session_state */
    float rms;          /* 0..1, dB-mapped and smoothed, ready to drive UI */
    float peak;         /* 0..1, fast attack / slow release */
    float speech_prob;  /* 0..1 */
    float bands[VOCARET_LEVEL_BANDS]; /* 0..1, log-spaced ~80 Hz..7.6 kHz */
    uint32_t reserved_;
    uint64_t audio_ms;  /* total audio pushed in this generation */
    /* audio_ms counts exactly the input audio pushed and accepted in this
     * generation (input samples / input_sample_rate), not what was ingested. */
} vocaret_level;

/* Wait-free snapshot computed on push_audio, so it stays live while a decode
 * is running. Intended to be read once per animation frame. */
VOCARET_API vocaret_status vocaret_session_get_level(vocaret_session *session,
                                                        vocaret_level *out_level);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* VOCARET_H */
