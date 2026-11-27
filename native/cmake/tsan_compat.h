/* Force-included into PARLANCE_SANITIZE=thread builds with libstdc++.
 *
 * libstdc++ implements condition_variable::wait_for/wait_until on
 * steady_clock with pthread_cond_clockwait(). The ThreadSanitizer runtime
 * shipped with GCC 11 does not intercept that function, so it never sees the
 * mutex being released inside the wait and reports a bogus "double lock of a
 * mutex" the next time anyone locks it. Undefining the configuration macro
 * makes the (header-only) timed waits use pthread_cond_timedwait(), which
 * TSan does intercept. Behaviour is otherwise identical.
 */
#ifndef PARLANCE_TSAN_COMPAT_H
#define PARLANCE_TSAN_COMPAT_H
#if defined(__cplusplus) && defined(__has_include)
#if __has_include(<bits/c++config.h>)
#include <bits/c++config.h>
#undef _GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT
#endif
#endif
#endif
