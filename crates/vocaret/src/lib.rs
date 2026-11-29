//! Safe Rust API for the Vocaret engine: streaming speech-to-text for chat
//! composers. Your application captures the microphone and pushes PCM; the
//! engine returns live text while the user speaks and cleaned text at each
//! pause. The engine is a C++ library (Parakeet and Whisper backends on
//! ggml), linked statically.
//!
//! ```no_run
//! use vocaret::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};
//!
//! # fn main() -> vocaret::Result<()> {
//! let engine = Engine::new(EngineConfig::default())?;
//! // Blocking; `load_model_async` returns a Future instead.
//! let model = engine.load_model(&ModelConfig::new("stt", "ggml-parakeet-ultra-q6_k.bin"))?;
//!
//! let config = SessionConfig::new(model.id())
//!     .with_sample_rate(48_000)                 // whatever your capture delivers
//!     .with_languages(["en", "de"])
//!     .with_vocabulary(["kubectl", "useEffect"]);
//! let session = engine.open_session(&config)?;
//!
//! let pcm: Vec<f32> = vec![0.0; 4800];          // 100 ms from your capture callback
//! session.push_audio(&pcm)?;                    // copies and returns
//! session.finish()?;                            // the user stopped
//! for event in session.blocking_events() {      // or `session.events()`, a Stream
//!     match event {
//!         // The whole take so far: settled text, then the live tail.
//!         Event::Partial(p) => println!("{}[{}]", p.transcript_stable(), p.transcript_unstable()),
//!         Event::Final(t) => println!("{}", t.transcript),
//!         _ => {}
//!     }
//! }
//! # Ok(()) }
//! ```
//!
//! The model file is not part of the crate; the repository's
//! `models/README.md` says where it comes from.
//!
//! # Threads and blocking
//! - [`Engine`], [`Session`] and [`Events`] are `Send + Sync`; every method
//!   may be called from any thread concurrently.
//! - This crate creates no async runtime and spawns no threads. The native
//!   core owns `max_parallel_decodes` decode workers, one ingest thread, and a
//!   short-lived loader per in-flight async load.
//! - Non-blocking: `push_audio*`, `finish`, `reset`, `cancel`, `set_context`,
//!   `level`, `try_next_event`, `open_session`, dropping a `Session`, the
//!   [`Events`] stream and [`Engine::load_model_async`].
//! - Blocking: [`Engine::load_model`], [`Session::next_event`] with a non-zero
//!   timeout, [`Session::blocking_events`], [`Session::transcribe`], and
//!   (bounded) destroying the engine ([`Engine::shutdown`] / last drop).
//!
//! # Features
//! - `serde` (default): `Serialize`/`Deserialize` for configs, events,
//!   requests/responses and [`Error`].
//! - `vendored` (default): build `native/` with CMake unless
//!   `VOCARET_LIB_DIR` points at prebuilt libraries.
//! - `log`: [`LogHandler::log_crate`] forwards native logs to the `log` crate.
//! - `static-libstdcxx`: link libstdc++ statically on GNU targets.
//! - `no-link`: don't link the native library (type-checking only).
#![deny(unsafe_op_in_unsafe_fn)]
#![deny(clippy::undocumented_unsafe_blocks)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used, clippy::panic, clippy::indexing_slicing))]
#![allow(clippy::unnecessary_cast)] // `as i32` on C enum aliases is a no-op on MSVC, not on every target
#![warn(missing_debug_implementations)]
// Configs are #[non_exhaustive]: Default + field assignment is the intended style.
#![cfg_attr(test, allow(clippy::field_reassign_with_default))]

mod config;
mod engine;
mod error;
mod event;
mod ffi;
mod session;
#[cfg(all(test, feature = "no-link"))]
mod stubs;

pub use config::{
    Cleanup, CleanupFlags, CommitPause, Context, EndpointOpenSilence, EngineConfig, GpuMode, LogFn, LogHandler,
    LogLevel, ModelConfig, OverrunPolicy, Quality, SessionConfig, VadMode, DEFAULT_SAMPLE_RATE,
};
pub use engine::{Engine, LoadModel, Model};
pub use error::{Error, Result};
pub use event::{
    Command, CommandKind, EngineStats, ErrorEvent, Event, EventMeta, Join, Level, ModelCapabilities, ModelInfo, Partial, SessionState,
    TranscribeRequest, TranscribeResponse, Transcript, Word, LEVEL_BANDS,
};
pub use futures_core::Stream;
pub use session::{BlockingEvents, Events, Session};

/// The raw bindings, for anything this crate does not wrap.
pub use vocaret_sys as sys;

/// ABI version this crate was built against (`VOCARET_ABI_VERSION`).
pub const ABI_VERSION: u32 = sys::VOCARET_ABI_VERSION;

/// ABI version of the linked native library.
#[cfg(not(feature = "no-link"))]
pub fn abi_version() -> u32 {
    // SAFETY: no preconditions.
    unsafe { sys::vocaret_abi_version() }
}

/// Version string of the linked native library.
#[cfg(not(feature = "no-link"))]
pub fn version() -> String {
    // SAFETY: returns a static NUL-terminated string.
    unsafe { ffi::cstr_lossy(sys::vocaret_version_string()) }
}

/// Backend name/version, SIMD and GPU features compiled into the native library.
#[cfg(not(feature = "no-link"))]
pub fn build_info() -> String {
    // SAFETY: returns a static NUL-terminated string.
    unsafe { ffi::cstr_lossy(sys::vocaret_build_info()) }
}

/// The library's name for a status code (static, never fails).
#[cfg(not(feature = "no-link"))]
pub fn status_string(code: i32) -> String {
    // SAFETY: documented as static and never NULL for any input.
    unsafe { ffi::cstr_lossy(sys::vocaret_status_string(code as sys::vocaret_status)) }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn assert_send_sync<T: Send + Sync>() {}
    fn assert_send<T: Send>() {}

    #[test]
    fn handles_are_send_and_sync() {
        assert_send_sync::<Engine>();
        assert_send_sync::<Session>();
        assert_send_sync::<Events>();
        assert_send_sync::<BlockingEvents>();
        assert_send_sync::<Model>();
        assert_send_sync::<LoadModel>();
        assert_send_sync::<Event>();
        assert_send_sync::<Error>();
        assert_send_sync::<EngineConfig>();
        assert_send_sync::<LogHandler>();
    }

    #[test]
    fn async_apis_are_send() {
        fn f(s: &Session, e: &Engine) {
            assert_send_val(s.transcribe_async(TranscribeRequest::default()));
            assert_send_val(e.load_model_async(ModelConfig::default()));
        }
        fn assert_send_val<T: Send>(_: T) {}
        let _ = f;
        assert_send::<LoadModel>();
    }

    /// With the link stubs every native call fails with INTERNAL; this proves
    /// the status + last-error-message path without the native library.
    #[cfg(feature = "no-link")]
    #[test]
    fn native_failure_is_mapped_with_message() {
        match Engine::new(EngineConfig::default()) {
            Err(Error::Internal { message }) => assert!(message.contains("no-link"), "{message}"),
            other => panic!("{other:?}"),
        }
    }

    #[test]
    fn builders_set_the_fields_they_name() {
        let c = SessionConfig::new("stt")
            .with_sample_rate(48_000)
            .with_languages(["en", "de"])
            .with_vocabulary(["kubectl"])
            .with_cleanup(Cleanup::Off)
            .with_word_details(true)
            .with_partials(false)
            .with_overrun_policy(OverrunPolicy::DropOldest);
        let mut want = SessionConfig::new("stt");
        want.input_sample_rate = 48_000;
        want.languages = vec!["en".into(), "de".into()];
        want.context.vocabulary = vec!["kubectl".into()];
        want.cleanup = Cleanup::Off;
        want.word_details = true;
        want.partials = false;
        want.overrun_policy = OverrunPolicy::DropOldest;
        assert_eq!(c, want);
        assert_eq!(SessionConfig::new("stt").push_to_talk().vad_mode, VadMode::Off);
        assert_eq!(SessionConfig::new("stt").with_vad_mode(VadMode::Energy).vad_mode, VadMode::Energy);
        let ctx = Context::new().with_preceding_text("so far");
        assert_eq!(SessionConfig::new("stt").with_context(ctx.clone()).context, ctx);
        let e = EngineConfig::new().with_num_threads(4).with_memory_budget(1 << 30);
        assert_eq!((e.num_threads, e.memory_budget_bytes), (4, 1 << 30));
        assert!(ModelConfig::new("stt", "m.bin").with_warmup(true).warmup);
    }

    #[cfg(feature = "serde")]
    mod serde_round_trips {
        use super::super::*;
        use serde::de::DeserializeOwned;
        use serde::Serialize;
        use std::fmt::Debug;

        fn round_trip<T: Serialize + DeserializeOwned + PartialEq + Debug>(v: &T) {
            let json = serde_json::to_string(v).unwrap();
            let back: T = serde_json::from_str(&json).unwrap();
            assert_eq!(&back, v, "{json}");
        }

        fn meta() -> EventMeta {
            EventMeta { sequence: 9, generation: 2, utterance_id: 3 }
        }

        fn transcript() -> Transcript {
            Transcript {
                meta: meta(),
                text: "kubectl get pods".into(),
                words: vec![Word {
                    text: "kubectl".into(),
                    start_ms: 10,
                    end_ms: 400,
                    confidence: 0.75,
                    vocabulary: true,
                    uncertain: false,
                    removed: false,
                    original: Some("cube cuddle".into()),
                }],
                language: "en".into(),
                language_confidence: 0.99,
                confidence: 0.8,
                audio_start_ms: 10,
                audio_end_ms: 1200,
                decode_ms: 55,
                latency_ms: 70,
                verbatim_text: "um kubectl get pods".into(),
                join: Join::Continue,
                transcript: "Deploy it, kubectl get pods".into(),
                transcript_stable_bytes: 10,
                command: Some(Command {
                    kind: CommandKind::Replace,
                    target: "pods".into(),
                    replacement: "nodes".into(),
                    said: "Replace pods with nodes.".into(),
                }),
            }
        }

        #[test]
        fn command_default_is_no_command() {
            assert_eq!(CommandKind::default(), CommandKind::Unknown(0));
            assert_eq!(Command::default().kind, CommandKind::Unknown(0));
            let c: Command = serde_json::from_str(r#"{"said": "x"}"#).unwrap();
            assert_eq!(c.kind, CommandKind::Unknown(0));
        }

        #[test]
        fn configs() {
            let mut e = EngineConfig::default();
            e.num_threads = 6;
            e.gpu = GpuMode::Off;
            e.vad_model_path = Some("silero.bin".into());
            e.log_level = LogLevel::Debug;
            round_trip(&e);
            round_trip(&ModelConfig::new("base", "fake:hello world"));
            let mut s = SessionConfig::new("base");
            s.languages = vec!["en".into(), "de".into()];
            s.initial_language = Some("de".into());
            s.quality = Quality::Accurate;
            s.vad_mode = VadMode::Silero;
            s.overrun_policy = OverrunPolicy::DropOldest;
            s.context = Context::new().with_preceding_text("so far").with_vocabulary(["Redis"]);
            s.partial_model_id = Some("tiny".into());
            s.commit_pause = CommitPause::Millis(300);
            s.commit_min_speech_ms = Some(1500);
            round_trip(&s);
            for p in [CommitPause::Default, CommitPause::Off, CommitPause::Millis(250)] {
                round_trip(&p);
            }
            assert_eq!(serde_json::to_value(CommitPause::Millis(300)).unwrap(), serde_json::json!({"millis": 300}));
            assert_eq!(serde_json::to_value(CommitPause::Off).unwrap(), serde_json::json!("off"));
            let s: SessionConfig =
                serde_json::from_str(r#"{"model_id":"big","partial_model_id":"tiny","commit_pause":{"millis":400}}"#)
                    .unwrap();
            assert_eq!(s.commit_pause, CommitPause::Millis(400));
            assert_eq!(s.commit_min_speech_ms, None);
            round_trip(&Context::default());
            for c in [
                Cleanup::Default,
                Cleanup::Off,
                Cleanup::Custom(CleanupFlags::ALL),
                Cleanup::Custom(CleanupFlags { numbers: true, ..CleanupFlags::DEFAULT }),
            ] {
                round_trip(&c);
            }
            assert_eq!(serde_json::to_value(Cleanup::Default).unwrap(), serde_json::json!("default"));
            assert_eq!(serde_json::to_value(Cleanup::Off).unwrap(), serde_json::json!("off"));
            assert_eq!(
                serde_json::to_value(Cleanup::Custom(CleanupFlags::DEFAULT)).unwrap(),
                serde_json::json!({"fillers": true, "repeats": true, "hygiene": true,
                    "self_correction": true, "spoken_punctuation": false, "numbers": false,
                    "spoken_symbols": true, "commands": true})
            );
            let c: Cleanup = serde_json::from_str(r#"{"fillers": true, "numbers": true}"#).unwrap();
            assert_eq!(c.flags(), CleanupFlags { fillers: true, numbers: true, ..CleanupFlags::NONE });
            assert!(serde_json::from_str::<Cleanup>(r#""sometimes""#).is_err());
            assert!(serde_json::from_str::<Cleanup>(r#"{"filler": true}"#).is_err(), "typos are rejected");
            for e in [EndpointOpenSilence::Default, EndpointOpenSilence::Off, EndpointOpenSilence::Millis(1500)] {
                round_trip(&e);
            }
            assert_eq!(
                serde_json::to_value(EndpointOpenSilence::Millis(1500)).unwrap(),
                serde_json::json!({"millis": 1500})
            );
            for j in [Join::First, Join::Sentence, Join::Continue, Join::None, Join::Replace, Join::Unknown(9)] {
                round_trip(&j);
            }
            let s: SessionConfig =
                serde_json::from_str(r#"{"model_id":"p","cleanup":"off","endpoint_open_silence":"off"}"#).unwrap();
            assert_eq!((s.cleanup, s.endpoint_open_silence), (Cleanup::Off, EndpointOpenSilence::Off));
            let s: SessionConfig = serde_json::from_str(r#"{"model_id":"p"}"#).unwrap();
            assert_eq!((s.cleanup, s.endpoint_open_silence), (Cleanup::Default, EndpointOpenSilence::Default));
        }

        #[test]
        fn configs_reject_unknown_keys_but_accept_partial_files() {
            fn rejects<T: DeserializeOwned + Debug>(json: &str) {
                let r = serde_json::from_str::<T>(json);
                assert!(r.is_err(), "{json} should be rejected, got {r:?}");
                let msg = format!("{}", r.unwrap_err());
                assert!(msg.contains("unknown field"), "{msg}");
            }
            rejects::<EngineConfig>(r#"{"num_thread": 4}"#);
            rejects::<SessionConfig>(r#"{"model_id": "m", "partial": false}"#);
            rejects::<SessionConfig>(r#"{"model_id": "m", "context": {"vocab": ["x"]}}"#);
            rejects::<Context>(r#"{"preceding": "x"}"#);
            rejects::<ModelConfig>(r#"{"id": "m", "file": "x.bin"}"#);
            rejects::<TranscribeRequest>(r#"{"sample": [0.0]}"#);
            // Partial files still work.
            let s: SessionConfig = serde_json::from_str(r#"{"model_id": "m", "partials": false}"#).unwrap();
            assert!(!s.partials);
            assert_eq!(serde_json::from_str::<EngineConfig>(r#"{"num_threads": 2}"#).unwrap().num_threads, 2);
            assert_eq!(serde_json::from_str::<ModelConfig>(r#"{"id": "m"}"#).unwrap().id, "m");
            // Output types stay lenient (newer libraries may add fields).
            let t: Transcript = serde_json::from_str(r#"{"text": "hi", "added_later": 1}"#).unwrap();
            assert_eq!(t.text, "hi");
        }

        #[test]
        fn engine_config_log_is_skipped() {
            let e = EngineConfig::default().with_log(LogLevel::Info, |_, _| {});
            let json = serde_json::to_value(&e).unwrap();
            assert!(json.get("log").is_none());
            assert_eq!(json["log_level"], "info");
            let back: EngineConfig = serde_json::from_value(json).unwrap();
            assert!(back.log.is_none());
        }

        #[test]
        fn partial_json_takes_defaults() {
            let s: SessionConfig =
                serde_json::from_str(r#"{"model_id":"base","quality":"fast","context":{"vocabulary":["k8s"]}}"#)
                    .unwrap();
            let mut want = SessionConfig::new("base");
            want.quality = Quality::Fast;
            want.context.vocabulary = vec!["k8s".into()];
            assert_eq!(s, want);
            let e: EngineConfig = serde_json::from_str(r#"{"num_threads": 2}"#).unwrap();
            assert_eq!(e.num_threads, 2);
            assert_eq!(e.max_sessions, EngineConfig::default().max_sessions);
            assert_eq!(serde_json::from_str::<EngineConfig>("{}").unwrap(), EngineConfig::default());
            assert_eq!(serde_json::from_str::<SessionConfig>("{}").unwrap(), SessionConfig::default());
            assert_eq!(serde_json::from_str::<ModelConfig>("{}").unwrap(), ModelConfig::default());
            assert_eq!(serde_json::from_str::<Context>("{}").unwrap(), Context::default());
            assert_eq!(serde_json::from_str::<TranscribeRequest>("{}").unwrap(), TranscribeRequest::default());
        }

        #[test]
        fn enums_are_snake_case() {
            assert_eq!(serde_json::to_string(&OverrunPolicy::DropOldest).unwrap(), r#""drop_oldest""#);
            assert_eq!(serde_json::to_string(&VadMode::Off).unwrap(), r#""off""#);
            assert_eq!(serde_json::to_string(&SessionState::Finalizing).unwrap(), r#""finalizing""#);
            assert_eq!(serde_json::from_str::<SessionState>(r#""from_the_future""#).unwrap(), SessionState::Unknown);
            for v in [GpuMode::Off, GpuMode::Auto] {
                round_trip(&v);
            }
            for v in [LogLevel::Off, LogLevel::Error, LogLevel::Warn, LogLevel::Info, LogLevel::Debug] {
                round_trip(&v);
            }
            for v in [Quality::Fast, Quality::Balanced, Quality::Accurate] {
                round_trip(&v);
            }
            for v in [VadMode::Auto, VadMode::Energy, VadMode::Silero, VadMode::Off] {
                round_trip(&v);
            }
        }

        #[test]
        fn every_event_variant() {
            let events = vec![
                Event::SpeechStart { meta: meta(), audio_start_ms: 120 },
                Event::Partial(Partial {
                    meta: meta(),
                    text: "hello wor".into(),
                    stable_bytes: 5,
                    language: "en".into(),
                    language_confidence: 0.5,
                    audio_start_ms: 1,
                    audio_end_ms: 2,
                    decode_ms: 3,
                    verbatim_text: "uh hello wor".into(),
                    transcript: "First. hello wor".into(),
                    transcript_stable_bytes: 7,
                }),
                Event::SpeechEnd { meta: meta(), audio_start_ms: 120, audio_end_ms: 900 },
                Event::Final(transcript()),
                Event::Finished { meta: meta() },
                Event::Cancelled { meta: meta() },
                Event::Overrun { meta: meta(), dropped_ms: 300 },
                Event::Error(ErrorEvent { meta: meta(), error: Error::from_status(40, "gpu lost") }),
                Event::Flushed { meta: meta() },
                Event::Unknown { meta: meta(), kind: 77 },
            ];
            assert_eq!(serde_json::to_value(&events[8]).unwrap()["type"], "flushed");
            for e in &events {
                round_trip(e);
            }
            let v = serde_json::to_value(&events[6]).unwrap();
            assert_eq!(v["type"], "overrun");
            assert_eq!(v["dropped_ms"], 300);
            let v = serde_json::to_value(&events[7]).unwrap();
            assert_eq!(v["type"], "error");
            assert_eq!(v["error"]["kind"], "backend");
            let p: Event = serde_json::from_str(r#"{"type":"partial","text":"hi"}"#).unwrap();
            assert!(matches!(p, Event::Partial(ref p) if p.text == "hi" && p.meta == EventMeta::default()));
        }

        #[test]
        fn other_types() {
            round_trip(&transcript());
            round_trip(&Word::default());
            round_trip(&EventMeta::default());
            round_trip(&Level {
                state: SessionState::Speech,
                rms: 0.5,
                peak: 0.75,
                speech_prob: 0.9,
                bands: [0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8],
                audio_ms: 12_345,
            });
            round_trip(&EngineStats { sessions_open: 1, decodes_total: 4, ..EngineStats::default() });
            let info = ModelInfo { id: "base".into(), model_type: "base.en".into(), ..ModelInfo::default() };
            round_trip(&info);
            assert_eq!(serde_json::to_value(&info).unwrap()["type"], "base.en");
            round_trip(&Model::from_id("base"));
            round_trip(&TranscribeRequest::from_i16(vec![1, -2, 3], 16_000).with_context(Context::default()));
            round_trip(&TranscribeRequest::from_f32(vec![0.25, -0.5], 48_000));
            round_trip(&TranscribeResponse {
                transcript: "Deploy it, kubectl get pods".into(),
                text: "kubectl get pods".into(),
                utterances: vec![transcript()],
                errors: vec![ErrorEvent { meta: meta(), error: Error::from_status(40, "decode failed") }],
                dropped_ms: 300,
                audio_ms: 1200,
                wall_ms: 80,
            });
            let lvl: Level = serde_json::from_str(r#"{"rms":0.5}"#).unwrap();
            assert_eq!(lvl.rms, 0.5);
            assert_eq!(lvl.state, SessionState::Listening);
        }
    }
}
