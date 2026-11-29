//! Link stubs for this crate's own unit tests under `--features no-link`.
//!
//! The unit-test binary contains the whole crate, so every `extern "C"`
//! symbol it references must resolve even though no native library is
//! linked. These definitions exist only in that binary (`cfg(test)` plus
//! `no-link`), never in a library build, so they cannot clash with the real
//! core. Every fallible stub fails with VOCARET_ERR_INTERNAL; none of the
//! link-free tests calls them on purpose.
#![allow(clippy::missing_safety_doc, clippy::undocumented_unsafe_blocks, unused_variables)]

use core::ffi::{c_char, c_void};
use vocaret_sys::*;

const MESSAGE: &[u8] = b"vocaret built with `no-link`: native library not available\0";

fn fail() -> vocaret_status {
    VOCARET_ERR_INTERNAL
}

#[no_mangle]
extern "C" fn vocaret_status_string(_s: vocaret_status) -> *const c_char {
    MESSAGE.as_ptr().cast()
}
#[no_mangle]
extern "C" fn vocaret_last_error_message() -> *const c_char {
    MESSAGE.as_ptr().cast()
}
#[no_mangle]
extern "C" fn vocaret_abi_version() -> u32 {
    // The real version, so that the ABI check passes and the first call that
    // needs the library is the one that fails.
    VOCARET_ABI_VERSION
}
#[no_mangle]
extern "C" fn vocaret_version_string() -> *const c_char {
    MESSAGE.as_ptr().cast()
}
#[no_mangle]
extern "C" fn vocaret_build_info() -> *const c_char {
    MESSAGE.as_ptr().cast()
}

macro_rules! init_stub {
    ($name:ident, $ty:ty) => {
        #[no_mangle]
        unsafe extern "C" fn $name(p: *mut $ty, _size: usize) {
            if !p.is_null() {
                // SAFETY: caller passes a valid, writable struct pointer.
                unsafe {
                    core::ptr::write_bytes(p, 0, 1);
                    (*p).struct_size = core::mem::size_of::<$ty>() as u32;
                }
            }
        }
    };
}
init_stub!(vocaret_engine_config_init_sized, vocaret_engine_config);
init_stub!(vocaret_model_config_init_sized, vocaret_model_config);
init_stub!(vocaret_context_init_sized, vocaret_context);
init_stub!(vocaret_session_config_init_sized, vocaret_session_config);

#[no_mangle]
extern "C" fn vocaret_engine_create(
    c: *const vocaret_engine_config,
    out: *mut *mut vocaret_engine,
) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_engine_destroy(e: *mut vocaret_engine) {}
#[no_mangle]
extern "C" fn vocaret_engine_get_stats(e: *mut vocaret_engine, s: *mut vocaret_engine_stats) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_engine_load_model(e: *mut vocaret_engine, c: *const vocaret_model_config) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_engine_load_model_async(
    e: *mut vocaret_engine,
    c: *const vocaret_model_config,
    done: vocaret_load_fn,
    user: *mut c_void,
) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_engine_unload_model(e: *mut vocaret_engine, id: *const c_char) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_engine_get_model_info(
    e: *mut vocaret_engine,
    id: *const c_char,
    out: *mut vocaret_model_info,
) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_open(
    e: *mut vocaret_engine,
    c: *const vocaret_session_config,
    out: *mut *mut vocaret_session,
) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_close(s: *mut vocaret_session) {}
#[no_mangle]
extern "C" fn vocaret_session_push_audio(s: *mut vocaret_session, p: *const f32, n: usize) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_push_audio_i16(s: *mut vocaret_session, p: *const i16, n: usize) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_finish(s: *mut vocaret_session) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_flush(s: *mut vocaret_session) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_reset(s: *mut vocaret_session) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_cancel(s: *mut vocaret_session) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_set_context(s: *mut vocaret_session, c: *const vocaret_context) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_poll(
    s: *mut vocaret_session,
    t: u32,
    out: *mut *mut vocaret_event,
) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_event_free(e: *mut vocaret_event) {}
#[no_mangle]
extern "C" fn vocaret_session_set_notify(
    s: *mut vocaret_session,
    f: vocaret_notify_fn,
    user: *mut c_void,
) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_get_level(s: *mut vocaret_session, out: *mut vocaret_level) -> vocaret_status {
    fail()
}
#[no_mangle]
extern "C" fn vocaret_session_wake(s: *mut vocaret_session) -> vocaret_status {
    fail()
}
