//! Small helpers for crossing the C boundary. Nothing in here panics.

use crate::error::{Error, Result};
use core::ffi::{c_char, CStr};
use std::ffi::CString;

/// Copies a C string, replacing invalid UTF-8. NULL becomes "".
///
/// # Safety
/// `p` must be NULL or point to a NUL-terminated string that stays valid for
/// the duration of this call.
pub(crate) unsafe fn cstr_lossy(p: *const c_char) -> String {
    if p.is_null() {
        return String::new();
    }
    // SAFETY: non-NULL and NUL-terminated per this function's contract.
    let s = unsafe { CStr::from_ptr(p) };
    s.to_string_lossy().into_owned()
}

/// Copies a fixed-size `char[N]` field, stopping at the first NUL or at the
/// end of the array if the library did not terminate it.
pub(crate) fn chars_lossy(chars: &[c_char]) -> String {
    let bytes: Vec<u8> = chars.iter().take_while(|&&c| c != 0).map(|&c| c as u8).collect();
    String::from_utf8_lossy(&bytes).into_owned()
}

/// Runs a callback body the library called, containing any panic: nothing may
/// unwind into the C caller.
pub(crate) fn contain_panic(f: impl FnOnce()) {
    if let Err(payload) = std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)) {
        // Dropping the payload can panic too (a payload whose Drop panics),
        // and that unwind would leave the `extern "C"` function: undefined
        // behaviour before Rust 1.81. Leak it instead.
        core::mem::forget(payload);
    }
}

/// Converts a Rust string for the library, naming the field on interior NUL.
pub(crate) fn cstring(field: &str, s: &str) -> Result<CString> {
    CString::new(s).map_err(|_| Error::InteriorNul { field: field.to_owned() })
}

/// Like [`cstring`] but empty strings become `None` (passed as NULL).
pub(crate) fn opt_cstring(field: &str, s: &str) -> Result<Option<CString>> {
    if s.is_empty() {
        Ok(None)
    } else {
        cstring(field, s).map(Some)
    }
}

pub(crate) fn ptr_or_null(s: &Option<CString>) -> *const c_char {
    s.as_ref().map_or(core::ptr::null(), |c| c.as_ptr())
}

/// usize -> u32 for counts that the library takes as `uint32_t`; a count that
/// does not fit is an error.
pub(crate) fn count_u32(field: &str, n: usize) -> Result<u32> {
    u32::try_from(n).map_err(|_| Error::InvalidRequest { message: format!("too many entries in `{field}`") })
}

/// Which library callback the current thread is running inside.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum CallbackKind {
    /// `vocaret_log_fn`: may run on any thread, including the caller's during
    /// `vocaret_engine_load_model`. Must not call vocaret at all.
    Log,
    /// `vocaret_load_fn`.
    Load,
    /// `vocaret_notify_fn` of the session whose `NotifyShared` is `tag`. It may
    /// only `set_notify(NULL)` and `close` that session.
    Notify,
}

impl CallbackKind {
    fn name(self) -> &'static str {
        match self {
            CallbackKind::Log => "log",
            CallbackKind::Load => "model-load",
            CallbackKind::Notify => "notify (waker)",
        }
    }
}

type CallbackState = Option<(CallbackKind, usize)>;

std::thread_local! {
    static IN_CALLBACK: core::cell::Cell<CallbackState> = const { core::cell::Cell::new(None) };
}

/// Marks the current thread as running inside a library callback for the
/// guard's lifetime, so that API calls made from it (from a log closure or a
/// waker that runs inline) fail with [`Error::CallbackReentry`] instead of
/// re-entering or deadlocking the library, and so that `Engine`/`Session`
/// drops on that thread only do what the header allows there.
pub(crate) struct CallbackGuard {
    prev: CallbackState,
}

impl CallbackGuard {
    /// `tag` identifies the object the callback belongs to (the session's
    /// `NotifyShared` address for `Notify`; unused otherwise).
    pub(crate) fn enter(kind: CallbackKind, tag: usize) -> CallbackGuard {
        let prev = IN_CALLBACK.try_with(|c| c.replace(Some((kind, tag)))).unwrap_or(None);
        CallbackGuard { prev }
    }
}

impl Drop for CallbackGuard {
    fn drop(&mut self) {
        let prev = self.prev;
        let _ = IN_CALLBACK.try_with(|c| c.set(prev));
    }
}

/// The callback this thread is inside, if any.
pub(crate) fn current_callback() -> CallbackState {
    IN_CALLBACK.try_with(|c| c.get()).unwrap_or(None)
}

pub(crate) fn in_callback() -> bool {
    current_callback().is_some()
}

/// Fails if called from inside any library callback: every API entry point
/// calls this first. Outside one, it first does what earlier callbacks had to
/// leave undone (a session dropped inside a log callback is closed here).
pub(crate) fn api_guard(api: &str) -> Result<()> {
    match current_callback() {
        None => {
            crate::session::run_deferred();
            Ok(())
        }
        Some((kind, _)) => Err(Error::CallbackReentry {
            message: format!("`{api}` called from inside a vocaret {} callback", kind.name()),
        }),
    }
}

/// Locks a mutex, ignoring poisoning (no code in this crate panics while
/// holding a lock; a user waker might, and that must not wedge the session).
pub(crate) fn lock<T>(m: &std::sync::Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}

/// Converts an optional timeout to the library's milliseconds:
/// `None` = wait forever, sub-millisecond non-zero durations round up to 1 ms,
/// anything too large is clamped just below `VOCARET_WAIT_FOREVER`.
pub(crate) fn timeout_ms(timeout: Option<core::time::Duration>) -> u32 {
    match timeout {
        None => vocaret_sys::VOCARET_WAIT_FOREVER,
        Some(d) if d.is_zero() => 0,
        Some(d) => {
            let ms = d.as_millis();
            let ms = if ms == 0 { 1 } else { ms };
            u32::try_from(ms).unwrap_or(u32::MAX).min(vocaret_sys::VOCARET_WAIT_FOREVER - 1)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::time::Duration;

    #[test]
    fn timeouts() {
        assert_eq!(timeout_ms(None), u32::MAX);
        assert_eq!(timeout_ms(Some(Duration::ZERO)), 0);
        assert_eq!(timeout_ms(Some(Duration::from_micros(10))), 1);
        assert_eq!(timeout_ms(Some(Duration::from_millis(250))), 250);
        assert_eq!(timeout_ms(Some(Duration::from_secs(u64::MAX))), u32::MAX - 1);
    }

    #[test]
    fn fixed_chars() {
        let a: [c_char; 8] = [b'e' as c_char, b'n' as c_char, 0, b'x' as c_char, 0, 0, 0, 0];
        assert_eq!(chars_lossy(&a), "en");
        let b: [c_char; 2] = [b'd' as c_char, b'e' as c_char];
        assert_eq!(chars_lossy(&b), "de");
        let bad: [c_char; 2] = [0xff_u8 as c_char, 0];
        assert_eq!(chars_lossy(&bad), "\u{fffd}");
    }

    #[test]
    fn cstrings() {
        assert!(matches!(cstring("id", "a\0b"), Err(Error::InteriorNul { .. })));
        assert!(opt_cstring("x", "").unwrap().is_none());
        // SAFETY: NULL is allowed.
        assert_eq!(unsafe { cstr_lossy(core::ptr::null()) }, "");
        let c = CString::new(vec![b'h', 0xc3, b'i']).unwrap();
        // SAFETY: valid NUL-terminated string.
        assert_eq!(unsafe { cstr_lossy(c.as_ptr()) }, "h\u{fffd}i");
    }

    #[test]
    fn callback_guard_nests_and_blocks_api_calls() {
        assert!(!in_callback());
        assert!(api_guard("x").is_ok());
        {
            let _a = CallbackGuard::enter(CallbackKind::Notify, 7);
            assert_eq!(current_callback(), Some((CallbackKind::Notify, 7)));
            {
                let _b = CallbackGuard::enter(CallbackKind::Log, 0);
                match api_guard("Session::level") {
                    Err(Error::CallbackReentry { message }) => {
                        assert!(message.contains("Session::level") && message.contains("log"), "{message}")
                    }
                    other => panic!("{other:?}"),
                }
            }
            assert_eq!(current_callback(), Some((CallbackKind::Notify, 7)));
        }
        assert!(!in_callback());
    }
}
