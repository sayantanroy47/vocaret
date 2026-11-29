//! Link-dependent checks against the real native library. Compiled to nothing
//! under `--features no-link`.
#![cfg(not(feature = "no-link"))]

use core::mem::{size_of, MaybeUninit};
use vocaret_sys::*;

#[test]
fn abi_version_matches_header() {
    // SAFETY: no preconditions; returns a plain integer.
    let runtime = unsafe { vocaret_abi_version() };
    assert_eq!(VOCARET_ABI_VERSION, runtime);
}

#[test]
fn status_string_is_static_and_non_null() {
    for code in [VOCARET_OK, VOCARET_ERR_OVERRUN, VOCARET_ERR_INTERNAL, 9999] {
        // SAFETY: documented as static and never NULL for any input.
        let p = unsafe { vocaret_status_string(code) };
        assert!(!p.is_null());
    }
}

macro_rules! init_sets_struct_size {
    ($name:ident, $ty:ty, $init:ident) => {
        #[test]
        fn $name() {
            let mut v = MaybeUninit::<$ty>::zeroed();
            // SAFETY: the init function writes a fully initialised struct.
            unsafe { $init(v.as_mut_ptr()) };
            // SAFETY: zeroed then initialised by the library.
            let v = unsafe { v.assume_init() };
            assert_eq!(v.struct_size as usize, size_of::<$ty>());
        }
    };
}

init_sets_struct_size!(engine_config_size, vocaret_engine_config, vocaret_engine_config_init);
init_sets_struct_size!(model_config_size, vocaret_model_config, vocaret_model_config_init);
init_sets_struct_size!(context_size, vocaret_context, vocaret_context_init);
init_sets_struct_size!(session_config_size, vocaret_session_config, vocaret_session_config_init);

#[test]
fn session_config_init_initialises_nested_context() {
    let mut v = MaybeUninit::<vocaret_session_config>::zeroed();
    // SAFETY: as above.
    let v = unsafe {
        vocaret_session_config_init(v.as_mut_ptr());
        v.assume_init()
    };
    assert_eq!(v.context.struct_size as usize, size_of::<vocaret_context>());
}

#[test]
fn session_config_appended_fields_default_to_zero_and_null() {
    let mut v = MaybeUninit::<vocaret_session_config>::zeroed();
    // SAFETY: as above.
    let v = unsafe {
        vocaret_session_config_init(v.as_mut_ptr());
        v.assume_init()
    };
    assert!(v.partial_model_id.is_null());
    assert_eq!(v.commit_pause_ms, 0);
    assert_eq!(v.commit_min_speech_ms, 0);
    assert_eq!(VOCARET_COMMIT_OFF, 0xFFFF_FFFF);
    assert_eq!(core::mem::offset_of!(vocaret_session_config, partial_model_id), 120);
    assert_eq!(core::mem::offset_of!(vocaret_session_config, commit_min_speech_ms), 132);
    // Pass 5: cleanup + endpoint_open_silence_ms.
    assert_eq!(v.cleanup, 0);
    assert_eq!(v.endpoint_open_silence_ms, 0);
    assert_eq!(core::mem::offset_of!(vocaret_session_config, cleanup), 136);
    assert_eq!(core::mem::offset_of!(vocaret_session_config, endpoint_open_silence_ms), 140);
    assert_eq!(v.struct_size as usize, 144);
    assert_eq!(VOCARET_CLEANUP_DEFAULT, 0xCF); // + self-correction, spoken symbols, commands
    assert_eq!(VOCARET_CLEANUP_OFF, 0x8000_0000);
    assert_eq!(VOCARET_ENDPOINT_OPEN_OFF, 0xFFFF_FFFF);
}

#[test]
fn appended_event_and_model_info_layout() {
    assert_eq!(core::mem::size_of::<vocaret_event>(), 160);
    assert_eq!(core::mem::offset_of!(vocaret_event, verbatim_text), 96);
    assert_eq!(core::mem::offset_of!(vocaret_event, join), 104);
    assert_eq!(core::mem::offset_of!(vocaret_event, transcript_stable_bytes), 108);
    assert_eq!(core::mem::offset_of!(vocaret_event, transcript), 112);
    // Pass 8: voice commands and per-word originals.
    assert_eq!(core::mem::offset_of!(vocaret_event, command), 120);
    assert_eq!(core::mem::offset_of!(vocaret_event, command_target), 128);
    assert_eq!(core::mem::offset_of!(vocaret_event, command_replacement), 136);
    assert_eq!(core::mem::offset_of!(vocaret_event, command_said), 144);
    assert_eq!(core::mem::offset_of!(vocaret_event, word_originals), 152);
    assert_eq!(core::mem::size_of::<vocaret_model_info>(), 160);
    assert_eq!((VOCARET_JOIN_FIRST, VOCARET_JOIN_SENTENCE, VOCARET_JOIN_CONTINUE), (0, 1, 2));
    assert_eq!(VOCARET_WORD_FLAG_REMOVED, 0x4);
}

#[test]
fn version_strings_are_non_null() {
    // SAFETY: static strings.
    unsafe {
        assert!(!vocaret_version_string().is_null());
        assert!(!vocaret_build_info().is_null());
        assert!(!vocaret_last_error_message().is_null());
    }
}

#[test]
fn model_info_has_explicit_padding_and_join_none() {
    assert_eq!(core::mem::offset_of!(vocaret_model_info, reserved_), 156);
    assert_eq!(VOCARET_JOIN_NONE, 3);
}

#[test]
fn init_sized_writes_the_given_size() {
    let mut v = MaybeUninit::<vocaret_session_config>::zeroed();
    // SAFETY: valid, writable struct; the size passed is the real size.
    let v = unsafe {
        vocaret_session_config_init_sized(v.as_mut_ptr(), size_of::<vocaret_session_config>());
        v.assume_init()
    };
    assert_eq!(v.struct_size as usize, size_of::<vocaret_session_config>());
    // The five fields where 0 is a real value get non-zero defaults.
    assert_eq!(v.partials, 1);
    assert_eq!(v.suppress_hallucinations, 1);
    assert_eq!(v.quality, VOCARET_QUALITY_BALANCED);
    let mut e = MaybeUninit::<vocaret_engine_config>::zeroed();
    // SAFETY: as above.
    let e = unsafe {
        vocaret_engine_config_init(e.as_mut_ptr());
        e.assume_init()
    };
    assert_eq!((e.gpu, e.log_level), (VOCARET_GPU_AUTO, VOCARET_LOG_WARN));
}

/// Builds an engine, a fake model and a session for the raw-ABI tests.
struct Fixture {
    engine: *mut vocaret_engine,
    session: *mut vocaret_session,
}

impl Fixture {
    fn new() -> Fixture {
        let mut ec = MaybeUninit::<vocaret_engine_config>::zeroed();
        let mut mc = MaybeUninit::<vocaret_model_config>::zeroed();
        let mut sc = MaybeUninit::<vocaret_session_config>::zeroed();
        let id = b"fake\0";
        let path = b"fake:\0";
        // SAFETY: structs are initialised by the init wrappers; strings are
        // NUL-terminated statics; out-pointers are valid.
        unsafe {
            vocaret_engine_config_init(ec.as_mut_ptr());
            let mut ec = ec.assume_init();
            ec.num_threads = 1;
            let mut engine = core::ptr::null_mut();
            assert_eq!(vocaret_engine_create(&ec, &mut engine), VOCARET_OK);
            vocaret_model_config_init(mc.as_mut_ptr());
            let mut mc = mc.assume_init();
            mc.id = id.as_ptr().cast();
            mc.path = path.as_ptr().cast();
            assert_eq!(vocaret_engine_load_model(engine, &mc), VOCARET_OK);
            vocaret_session_config_init(sc.as_mut_ptr());
            let mut sc = sc.assume_init();
            sc.model_id = id.as_ptr().cast();
            let mut session = core::ptr::null_mut();
            assert_eq!(vocaret_session_open(engine, &sc, &mut session), VOCARET_OK);
            Fixture { engine, session }
        }
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        // SAFETY: no other call on these handles is in flight.
        unsafe {
            vocaret_session_close(self.session);
            vocaret_engine_destroy(self.engine);
        }
    }
}

#[test]
fn out_structs_require_their_size() {
    let f = Fixture::new();
    // SAFETY: valid handles and out-pointers.
    unsafe {
        let mut level: vocaret_level = MaybeUninit::zeroed().assume_init();
        assert_eq!(vocaret_session_get_level(f.session, &mut level), VOCARET_ERR_INVALID_ARGUMENT, "size 0");
        level.struct_size = size_of::<vocaret_level>() as u32;
        assert_eq!(vocaret_session_get_level(f.session, &mut level), VOCARET_OK);
        assert_eq!(level.struct_size as usize, size_of::<vocaret_level>());

        let mut stats: vocaret_engine_stats = MaybeUninit::zeroed().assume_init();
        assert_eq!(vocaret_engine_get_stats(f.engine, &mut stats), VOCARET_ERR_INVALID_ARGUMENT);
        stats.struct_size = size_of::<vocaret_engine_stats>() as u32 - 8;
        assert_eq!(
            vocaret_engine_get_stats(f.engine, &mut stats),
            VOCARET_ERR_INVALID_ARGUMENT,
            "not a released size"
        );
        stats.struct_size = size_of::<vocaret_engine_stats>() as u32;
        assert_eq!(vocaret_engine_get_stats(f.engine, &mut stats), VOCARET_OK);
        assert_eq!(stats.sessions_open, 1);

        let mut info: vocaret_model_info = MaybeUninit::zeroed().assume_init();
        assert_eq!(
            vocaret_engine_get_model_info(f.engine, c"fake".as_ptr(), &mut info),
            VOCARET_ERR_INVALID_ARGUMENT
        );
        info.struct_size = size_of::<vocaret_model_info>() as u32;
        assert_eq!(vocaret_engine_get_model_info(f.engine, c"fake".as_ptr(), &mut info), VOCARET_OK);
        assert_eq!(info.reserved_, 0);
    }
}

#[test]
fn input_structs_reject_unreleased_sizes() {
    let f = Fixture::new();
    // SAFETY: valid handle; the context is initialised and then given a bad size.
    unsafe {
        let mut c = MaybeUninit::<vocaret_context>::zeroed();
        vocaret_context_init(c.as_mut_ptr());
        let mut c = c.assume_init();
        assert_eq!(vocaret_session_set_context(f.session, &c), VOCARET_OK);
        c.struct_size = 0;
        assert_eq!(vocaret_session_set_context(f.session, &c), VOCARET_ERR_INVALID_ARGUMENT);
        c.struct_size = size_of::<vocaret_context>() as u32 - 4;
        assert_eq!(vocaret_session_set_context(f.session, &c), VOCARET_ERR_INVALID_ARGUMENT);
        c.struct_size = size_of::<vocaret_context>() as u32 + 64; // a newer caller
        assert_eq!(vocaret_session_set_context(f.session, &c), VOCARET_OK);
    }
}

#[test]
fn wake_releases_a_parked_poll_and_is_sticky() {
    struct Ptr(*mut vocaret_session);
    // SAFETY: the test only uses the handle as the header allows across threads.
    unsafe impl Send for Ptr {}
    let f = Fixture::new();
    let p = Ptr(f.session);
    let poller = std::thread::spawn(move || {
        let p = p;
        let mut ev = core::ptr::null_mut();
        // SAFETY: valid handle; close happens only after this thread is joined.
        let st = unsafe { vocaret_session_poll(p.0, VOCARET_WAIT_FOREVER, &mut ev) };
        (st, ev.is_null())
    });
    std::thread::sleep(std::time::Duration::from_millis(200));
    // SAFETY: valid handle; wake never frees.
    assert_eq!(unsafe { vocaret_session_wake(f.session) }, VOCARET_OK);
    let (st, null) = poller.join().expect("poller");
    assert_eq!((st, null), (VOCARET_ERR_CANCELLED, true));
    let mut ev = core::ptr::null_mut();
    // SAFETY: as above.
    let st = unsafe { vocaret_session_poll(f.session, 0, &mut ev) };
    assert_eq!((st, ev.is_null()), (VOCARET_ERR_CANCELLED, true), "sticky");
    // SAFETY: as above; calling wake again is a no-op.
    assert_eq!(unsafe { vocaret_session_wake(f.session) }, VOCARET_OK);
}
