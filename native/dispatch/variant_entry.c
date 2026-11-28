/* The one exported symbol of an engine library built for run-time dispatch
 * (parlance-avx2, parlance-sse4; CMake option PARLANCE_VARIANT). It hands the
 * loader (parlance_dispatch.c) every API function in one table. Naming the
 * functions here is also what pulls them out of the static library into the
 * shared one, on every toolchain, without a .def file or whole-archive flags.
 */
#include "parlance_api_list.h"

#if defined(_WIN32)
#  define PARLANCE_VARIANT_EXPORT __declspec(dllexport)
#else
#  define PARLANCE_VARIANT_EXPORT __attribute__((visibility("default")))
#endif

#ifndef PARLANCE_X86_BASELINE_NAME
#  define PARLANCE_X86_BASELINE_NAME "unknown"
#endif

#define PARLANCE_ENTRY_X(ret, name, params, args, fallback) name,
#define PARLANCE_ENTRY_V(name, params, args, fallback) name,

PARLANCE_VARIANT_EXPORT const parlance_variant_table *parlance_variant_get(void) {
    static const parlance_variant_table table = {(uint32_t)sizeof(parlance_variant_table), PARLANCE_ABI_VERSION,
                                                 PARLANCE_X86_BASELINE_NAME,
                                                 PARLANCE_API_LIST(PARLANCE_ENTRY_X, PARLANCE_ENTRY_V)};
    return &table;
}
