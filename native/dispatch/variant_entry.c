/* The one exported symbol of an engine library built for run-time dispatch
 * (vocaret-avx2, vocaret-sse4; CMake option VOCARET_VARIANT). It hands the
 * loader (vocaret_dispatch.c) every API function in one table. Naming the
 * functions here is also what pulls them out of the static library into the
 * shared one, on every toolchain, without a .def file or whole-archive flags.
 */
#include "vocaret_api_list.h"

#if defined(_WIN32)
#  define VOCARET_VARIANT_EXPORT __declspec(dllexport)
#else
#  define VOCARET_VARIANT_EXPORT __attribute__((visibility("default")))
#endif

#ifndef VOCARET_X86_BASELINE_NAME
#  define VOCARET_X86_BASELINE_NAME "unknown"
#endif

#define VOCARET_ENTRY_X(ret, name, params, args, fallback) name,
#define VOCARET_ENTRY_V(name, params, args, fallback) name,

VOCARET_VARIANT_EXPORT const vocaret_variant_table *vocaret_variant_get(void) {
    static const vocaret_variant_table table = {(uint32_t)sizeof(vocaret_variant_table), VOCARET_ABI_VERSION,
                                                 VOCARET_X86_BASELINE_NAME,
                                                 VOCARET_API_LIST(VOCARET_ENTRY_X, VOCARET_ENTRY_V)};
    return &table;
}
