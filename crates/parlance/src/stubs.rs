//! Link stubs for this crate's own unit tests under `--features no-link`.
//!
//! The unit-test binary contains the whole crate, so every `extern "C"`
//! symbol it references must resolve even though no native library is
//! linked. These definitions exist only in that binary (`cfg(test)` plus
//! `no-link`), never in a library build, so they cannot clash with the real
//! core. Every fallible stub fails with PARLANCE_ERR_INTERNAL; none of the
//! link-free tests calls them on purpose.
#![allow(clippy::missing_safety_doc, clippy::undocumented_unsafe_blocks, unused_variables)]

use core::ffi::{c_char, c_void};
use parlance_sys::*;

const MESSAGE: &[u8] = b"parlance built with `no-link`: native library not available\0";

fn fail() -> parlance_status {
    PARLANCE_ERR_INTERNAL
}

#[no_mangle]
extern "C" fn parlance_status_string(_s: parlance_status) -> *const c_char {
    MESSAGE.as_ptr().cast()
}
#[no_mangle]
extern "C" fn parlance_last_error_message() -> *const c_char {
    MESSAGE.as_ptr().cast()
}
#[no_mangle]
extern "C" fn parlance_abi_version() -> u32 {
    0
}
#[no_mangle]
extern "C" fn parlance_version_string() -> *const c_char {
    MESSAGE.as_ptr().cast()
}
#[no_mangle]
extern "C" fn parlance_build_info() -> *const c_char {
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
init_stub!(parlance_engine_config_init_sized, parlance_engine_config);
init_stub!(parlance_model_config_init_sized, parlance_model_config);
init_stub!(parlance_context_init_sized, parlance_context);
init_stub!(parlance_session_config_init_sized, parlance_session_config);

#[no_mangle]
extern "C" fn parlance_engine_create(
    c: *const parlance_engine_config,
    out: *mut *mut parlance_engine,
) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_engine_destroy(e: *mut parlance_engine) {}
#[no_mangle]
extern "C" fn parlance_engine_get_stats(e: *mut parlance_engine, s: *mut parlance_engine_stats) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_engine_load_model(e: *mut parlance_engine, c: *const parlance_model_config) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_engine_load_model_async(
    e: *mut parlance_engine,
    c: *const parlance_model_config,
    done: parlance_load_fn,
    user: *mut c_void,
) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_engine_unload_model(e: *mut parlance_engine, id: *const c_char) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_engine_get_model_info(
    e: *mut parlance_engine,
    id: *const c_char,
    out: *mut parlance_model_info,
) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_open(
    e: *mut parlance_engine,
    c: *const parlance_session_config,
    out: *mut *mut parlance_session,
) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_close(s: *mut parlance_session) {}
#[no_mangle]
extern "C" fn parlance_session_push_audio(s: *mut parlance_session, p: *const f32, n: usize) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_push_audio_i16(s: *mut parlance_session, p: *const i16, n: usize) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_finish(s: *mut parlance_session) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_flush(s: *mut parlance_session) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_reset(s: *mut parlance_session) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_cancel(s: *mut parlance_session) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_set_context(s: *mut parlance_session, c: *const parlance_context) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_poll(
    s: *mut parlance_session,
    t: u32,
    out: *mut *mut parlance_event,
) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_event_free(e: *mut parlance_event) {}
#[no_mangle]
extern "C" fn parlance_session_set_notify(
    s: *mut parlance_session,
    f: parlance_notify_fn,
    user: *mut c_void,
) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_get_level(s: *mut parlance_session, out: *mut parlance_level) -> parlance_status {
    fail()
}
#[no_mangle]
extern "C" fn parlance_session_wake(s: *mut parlance_session) -> parlance_status {
    fail()
}
