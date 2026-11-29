/* Run-time SIMD dispatch: the library a host links instead of the engine.
 *
 * The engine has no dispatch inside (whisper.cpp/ggml are compiled for one
 * instruction set), so the same engine is built more than once, each as a
 * self-contained shared library:
 *
 *   vocaret-avx2    AVX2 + FMA + F16C  (Intel Haswell 2013 / AMD Zen and later)
 *   vocaret-sse4    SSE4.2             (any x86-64 laptop of the last 15 years)
 *
 * This file implements the whole C API of vocaret.h. On the first call it
 * looks at the CPU, loads the best library it can run, and from then on
 * every function forwards to that library. Nothing here depends on the
 * engine: it is plain C with no C++ runtime.
 *
 * Where the libraries are looked for, in order:
 *   1. the directory in the environment variable VOCARET_LIBRARY_DIR
 *      (a host can set it in its own process before the first call);
 *   2. the directory of the executable or shared library this code is in,
 *      and its sibling ../lib (the install layout: bin/ and lib/);
 *   3. the system's own search (PATH, LD_LIBRARY_PATH, rpath).
 *
 * VOCARET_DISPATCH_BASELINE=avx2|sse4 forces one library (tests, support).
 *
 * If no library can be loaded, nothing crashes: vocaret_engine_create
 * returns VOCARET_ERR_UNSUPPORTED and vocaret_last_error_message() says
 * which files were tried and why each failed.
 */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE /* dladdr */
#endif

#include "vocaret_api_list.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
#  include <intrin.h>
#  include <immintrin.h>
#else
#  include <dlfcn.h>
#  include <limits.h>
#  include <pthread.h>
#  if defined(__x86_64__) || defined(__i386__)
#    include <cpuid.h>
#  endif
#endif

#ifndef PD_VERSION
#  define PD_VERSION "0.0.0"
#endif

#if defined(_WIN32)
#  define PD_LIB_PREFIX "vocaret-"
#  define PD_LIB_SUFFIX ".dll"
#  define PD_SEP '\\'
#elif defined(__APPLE__)
#  define PD_LIB_PREFIX "libvocaret-"
#  define PD_LIB_SUFFIX ".dylib"
#  define PD_SEP '/'
#else
#  define PD_LIB_PREFIX "libvocaret-"
#  define PD_LIB_SUFFIX ".so"
#  define PD_SEP '/'
#endif

#define PD_PATH_MAX 2048

static const vocaret_variant_table *g_table; /* written once, under the once guard */
static char g_error[1536];                    /* why nothing was loaded; written once */
static char g_info[256];

/* ------------------------------------------------------------------ cpu --- */

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
static void pd_cpuid(unsigned leaf, unsigned sub, unsigned r[4]) {
#  if defined(_MSC_VER)
    int v[4] = {0, 0, 0, 0};
    __cpuidex(v, (int)leaf, (int)sub);
    r[0] = (unsigned)v[0];
    r[1] = (unsigned)v[1];
    r[2] = (unsigned)v[2];
    r[3] = (unsigned)v[3];
#  else
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(leaf, sub, a, b, c, d);
    r[0] = a;
    r[1] = b;
    r[2] = c;
    r[3] = d;
#  endif
}

static unsigned long long pd_xcr0(void) {
#  if defined(_MSC_VER)
    return _xgetbv(0);
#  else
    unsigned eax = 0, edx = 0;
    __asm__ volatile(".byte 0x0f, 0x01, 0xd0" : "=a"(eax), "=d"(edx) : "c"(0)); /* xgetbv */
    return ((unsigned long long)edx << 32) | eax;
#  endif
}

/* 2 = AVX2 + FMA + F16C usable, 0 = SSE4.2 only, -1 = not even that. */
static int pd_cpu_level(void) {
    unsigned r[4] = {0, 0, 0, 0};
    unsigned max_leaf, ecx;
    int ymm, avx2 = 0;
    pd_cpuid(0, 0, r);
    max_leaf = r[0];
    if (max_leaf < 1) return -1;
    pd_cpuid(1, 0, r);
    ecx = r[2];
    if (!(ecx & (1u << 20))) return -1; /* SSE4.2 */
    /* AVX needs the OS to save the YMM state: OSXSAVE, then XCR0 bits 1 and 2. */
    ymm = (ecx & (1u << 27)) && (pd_xcr0() & 0x6) == 0x6;
    if (max_leaf >= 7) {
        pd_cpuid(7, 0, r);
        avx2 = (r[1] & (1u << 5)) != 0;
    }
    if (ymm && avx2 && (ecx & (1u << 28)) /* AVX */ && (ecx & (1u << 12)) /* FMA */ && (ecx & (1u << 29)) /* F16C */)
        return 2;
    return 0;
}
#else
static int pd_cpu_level(void) { return -1; } /* dispatch is for x86: other targets ship one library */
#endif

/* -------------------------------------------------------------- loading --- */

static void pd_note(const char *fmt, const char *a, const char *b) {
    const size_t used = strlen(g_error);
    if (used + 8 >= sizeof(g_error)) return;
    snprintf(g_error + used, sizeof(g_error) - used, fmt, a, b);
}

#if defined(_WIN32)

static int pd_wide(const char *utf8, wchar_t *out, int n) { return MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, n) > 0; }

static void pd_last_os_error(char *out, size_t n) {
    const DWORD code = GetLastError();
    wchar_t w[256];
    DWORD len = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, w, 256, NULL);
    while (len > 0 && (w[len - 1] == L'\r' || w[len - 1] == L'\n' || w[len - 1] == L'.' || w[len - 1] == L' ')) w[--len] = 0;
    if (len == 0 || WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) <= 0)
        snprintf(out, n, "error %lu", (unsigned long)code);
}

/* Directory (UTF-8, no trailing separator) of the module this code is in. */
static int pd_module_dir(char *out, size_t n) {
    HMODULE hm = NULL;
    wchar_t w[PD_PATH_MAX];
    DWORD len;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)(void *)&pd_module_dir, &hm))
        return 0;
    len = GetModuleFileNameW(hm, w, PD_PATH_MAX);
    if (len == 0 || len >= PD_PATH_MAX) return 0;
    while (len > 0 && w[len - 1] != L'\\' && w[len - 1] != L'/') --len;
    if (len == 0) return 0;
    w[len - 1] = 0;
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) > 0;
}

static int pd_env(const char *name, char *out, size_t n) {
    wchar_t wname[64], w[PD_PATH_MAX];
    DWORD len;
    if (!pd_wide(name, wname, 64)) return 0;
    len = GetEnvironmentVariableW(wname, w, PD_PATH_MAX);
    if (len == 0 || len >= PD_PATH_MAX) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL) > 0;
}

static void *pd_open(const char *path, int absolute, char *why, size_t why_n) {
    wchar_t w[PD_PATH_MAX];
    HMODULE h;
    if (!pd_wide(path, w, PD_PATH_MAX)) {
        snprintf(why, why_n, "path is not valid UTF-8");
        return NULL;
    }
    /* ALTERED_SEARCH_PATH: the library's own dependencies resolve next to it.
     * A bare name is looked up in the application directory, the system
     * directory and directories the host added with AddDllDirectory; never in
     * the current directory or PATH, where anyone could have put a file. */
    h = LoadLibraryExW(w, NULL, absolute ? LOAD_WITH_ALTERED_SEARCH_PATH : LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!h) pd_last_os_error(why, why_n);
    return (void *)h;
}

static void *pd_symbol(void *lib, const char *name) { return (void *)GetProcAddress((HMODULE)lib, name); }
static void pd_close(void *lib) { FreeLibrary((HMODULE)lib); }

#else /* POSIX */

static int pd_module_dir(char *out, size_t n) {
    Dl_info info;
    char real[PATH_MAX];
    const char *path;
    size_t len;
    if (!dladdr((void *)&pd_module_dir, &info) || !info.dli_fname) return 0;
    path = realpath(info.dli_fname, real) ? real : info.dli_fname;
    len = strlen(path);
    while (len > 0 && path[len - 1] != '/') --len;
    if (len == 0 || len >= n) return 0;
    memcpy(out, path, len - 1);
    out[len - 1] = 0;
    return 1;
}

static int pd_env(const char *name, char *out, size_t n) {
    const char *v = getenv(name);
    if (!v || !*v || strlen(v) >= n) return 0;
    strcpy(out, v);
    return 1;
}

static void *pd_open(const char *path, int absolute, char *why, size_t why_n) {
    void *h;
    (void)absolute;
    h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        const char *e = dlerror();
        snprintf(why, why_n, "%s", e ? e : "dlopen failed");
    }
    return h;
}

static void *pd_symbol(void *lib, const char *name) { return dlsym(lib, name); }
static void pd_close(void *lib) { dlclose(lib); }

#endif

/* Loads one library file and checks that it is an engine this loader can drive. */
static const vocaret_variant_table *pd_try_file(const char *path, int absolute) {
    char why[512];
    void *lib;
    vocaret_variant_get_fn get;
    const vocaret_variant_table *t;
    why[0] = 0;
    lib = pd_open(path, absolute, why, sizeof(why));
    if (!lib) {
        pd_note("\n  %s: %s", path, why);
        return NULL;
    }
    get = (vocaret_variant_get_fn)pd_symbol(lib, VOCARET_VARIANT_SYMBOL);
    t = get ? get() : NULL;
    if (!t) {
        pd_note("\n  %s: %s", path, "not a vocaret engine library (no " VOCARET_VARIANT_SYMBOL ")");
    } else if (t->abi_version != VOCARET_ABI_VERSION) {
        pd_note("\n  %s: %s", path, "built for a different ABI version than this loader");
        t = NULL;
    } else if (t->table_size < sizeof(vocaret_variant_table)) {
        pd_note("\n  %s: %s", path, "older than this loader (its function table is shorter)");
        t = NULL;
    }
    if (!t) pd_close(lib);
    return t; /* the library stays loaded for the life of the process */
}

static const vocaret_variant_table *pd_try_baseline(const char *baseline) {
    char dir[PD_PATH_MAX], path[PD_PATH_MAX + 96];
    const vocaret_variant_table *t;
    if (strlen(baseline) > 24) return NULL;
    if (pd_env("VOCARET_LIBRARY_DIR", dir, sizeof(dir))) {
        snprintf(path, sizeof(path), "%s%c" PD_LIB_PREFIX "%s" PD_LIB_SUFFIX, dir, PD_SEP, baseline);
        if ((t = pd_try_file(path, 1)) != NULL) return t;
    }
    if (pd_module_dir(dir, sizeof(dir))) {
        snprintf(path, sizeof(path), "%s%c" PD_LIB_PREFIX "%s" PD_LIB_SUFFIX, dir, PD_SEP, baseline);
        if ((t = pd_try_file(path, 1)) != NULL) return t;
        snprintf(path, sizeof(path), "%s%c..%clib%c" PD_LIB_PREFIX "%s" PD_LIB_SUFFIX, dir, PD_SEP, PD_SEP, PD_SEP, baseline);
        if ((t = pd_try_file(path, 1)) != NULL) return t;
    }
    snprintf(path, sizeof(path), PD_LIB_PREFIX "%s" PD_LIB_SUFFIX, baseline);
    return pd_try_file(path, 0);
}

static void pd_load(void) {
    char forced[32];
    const char *order[2];
    int n = 0, i;
    const int level = pd_cpu_level();
    snprintf(g_error, sizeof(g_error), "vocaret: no engine library could be loaded.");
    if (pd_env("VOCARET_DISPATCH_BASELINE", forced, sizeof(forced))) {
        order[n++] = forced;
    } else {
        if (level >= 2) order[n++] = "avx2";
        if (level >= 0) order[n++] = "sse4";
    }
    if (n == 0) {
        pd_note("%s%s", " This CPU does not support SSE4.2, which every build of the engine needs.", "");
        return;
    }
    for (i = 0; i < n && !g_table; ++i) g_table = pd_try_baseline(order[i]);
    if (g_table) {
        g_error[0] = 0;
        return;
    }
    pd_note("%s%s", "\n  Put " PD_LIB_PREFIX "avx2" PD_LIB_SUFFIX " and " PD_LIB_PREFIX "sse4" PD_LIB_SUFFIX
                    " next to the executable, or set VOCARET_LIBRARY_DIR to their directory.",
            "");
}

#if defined(_WIN32)
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK pd_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    pd_load();
    return TRUE;
}
static const vocaret_variant_table *pd_table(void) {
    InitOnceExecuteOnce(&g_once, pd_once_cb, NULL, NULL);
    return g_table;
}
#else
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static const vocaret_variant_table *pd_table(void) {
    pthread_once(&g_once, pd_load);
    return g_table;
}
#endif

/* ------------------------------------------- answers without a library --- */

static const char *pd_error(void) { return g_error; }

static const char *pd_build_info(void) {
    /* Racy only in that two threads may write the same bytes. */
    snprintf(g_info, sizeof(g_info), "vocaret %s; abi %u; dispatch loader, no engine library loaded", PD_VERSION,
             (unsigned)VOCARET_ABI_VERSION);
    return g_info;
}

static const char *pd_status_string(vocaret_status status) {
    switch (status) {
    case VOCARET_OK: return "ok";
    case VOCARET_ERR_INVALID_ARGUMENT: return "invalid argument";
    case VOCARET_ERR_INVALID_CONFIG: return "invalid config";
    case VOCARET_ERR_INVALID_STATE: return "invalid state";
    case VOCARET_ERR_UNSUPPORTED: return "unsupported";
    case VOCARET_ERR_MODEL_NOT_FOUND: return "model not found";
    case VOCARET_ERR_MODEL_INVALID: return "model invalid";
    case VOCARET_ERR_MODEL_NOT_LOADED: return "model not loaded";
    case VOCARET_ERR_MODEL_EXISTS: return "model exists";
    case VOCARET_ERR_MODEL_IN_USE: return "model in use";
    case VOCARET_ERR_OUT_OF_MEMORY: return "out of memory";
    case VOCARET_ERR_BUDGET_EXCEEDED: return "memory budget exceeded";
    case VOCARET_ERR_TOO_MANY_SESSIONS: return "too many sessions";
    case VOCARET_ERR_OVERRUN: return "overrun";
    case VOCARET_ERR_CANCELLED: return "cancelled";
    case VOCARET_ERR_SHUTDOWN: return "shutdown";
    case VOCARET_ERR_BACKEND: return "backend error";
    case VOCARET_ERR_INTERNAL: return "internal error";
    default: return "unknown status";
    }
}

/* *_init_sized without a library: a zeroed struct of the caller's size, so
 * the create/open call that follows fails cleanly instead of reading junk. */
static void pd_zero(void *p, size_t struct_size, size_t full) {
    const size_t n = struct_size < full ? struct_size : full;
    if (!p || n < sizeof(uint32_t)) return;
    memset(p, 0, n);
    *(uint32_t *)p = (uint32_t)struct_size;
}

static vocaret_status pd_no_library_out(void **out) {
    if (out) *out = NULL;
    return VOCARET_ERR_UNSUPPORTED;
}

/* ------------------------------------------------------------ the API ---- */

#define PD_FORWARD_X(ret, name, params, args, fallback)                                                \
    ret name params {                                                                                  \
        const vocaret_variant_table *t = pd_table();                                                   \
        if (!t) return fallback;                                                                       \
        return t->name args;                                                                           \
    }
#define PD_FORWARD_V(name, params, args, fallback)                                                     \
    void name params {                                                                                 \
        const vocaret_variant_table *t = pd_table();                                                   \
        if (t) {                                                                                       \
            t->name args;                                                                              \
        } else {                                                                                       \
            fallback;                                                                                  \
        }                                                                                              \
    }

VOCARET_API_LIST(PD_FORWARD_X, PD_FORWARD_V)

/* Which engine library is in use: "avx2", "sse4", or "" when none loaded.
 * Not part of vocaret.h (the static engine has no such thing); declare it
 * yourself if you want to log it. vocaret_build_info() says it too. */
const char *vocaret_dispatch_baseline(void) {
    const vocaret_variant_table *t = pd_table();
    return t && t->baseline ? t->baseline : "";
}
