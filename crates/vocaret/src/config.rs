//! Configuration types and their conversion to the C structs.
//!
//! Every config derives `Default` with values that mirror the native
//! `vocaret_*_init` functions (a link-dependent test checks this), and with
//! the `serde` feature every config accepts partial JSON/TOML: missing fields
//! take their default. Fields documented as "0 = library default" pass 0
//! through and let the native core pick.

use crate::error::{Error, Result};
use crate::ffi::{count_u32, cstring, opt_cstring, ptr_or_null};
use core::ffi::c_char;
use core::fmt;
use vocaret_sys as sys;
use std::ffi::CString;
use std::path::PathBuf;
use std::sync::Arc;

#[cfg(feature = "serde")]
use serde::{Deserialize, Serialize};

/// Use of a GPU backend (`vocaret_gpu_mode`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum GpuMode {
    /// CPU only.
    Off,
    /// Use a GPU backend if this build has one and a device works.
    #[default]
    Auto,
}

impl GpuMode {
    pub(crate) fn to_c(self) -> i32 {
        (match self {
            GpuMode::Off => sys::VOCARET_GPU_OFF,
            GpuMode::Auto => sys::VOCARET_GPU_AUTO,
        }) as i32
    }
}

/// Native log verbosity (`vocaret_log_level`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum LogLevel {
    Off,
    Error,
    #[default]
    Warn,
    Info,
    Debug,
}

impl LogLevel {
    pub(crate) fn to_c(self) -> i32 {
        (match self {
            LogLevel::Off => sys::VOCARET_LOG_OFF,
            LogLevel::Error => sys::VOCARET_LOG_ERROR,
            LogLevel::Warn => sys::VOCARET_LOG_WARN,
            LogLevel::Info => sys::VOCARET_LOG_INFO,
            LogLevel::Debug => sys::VOCARET_LOG_DEBUG,
        }) as i32
    }

    /// Unknown values from C are treated as the most verbose level, so a newer
    /// library's extra-verbose lines are still delivered rather than lost.
    pub(crate) fn from_c(v: i32) -> LogLevel {
        match v {
            x if x == sys::VOCARET_LOG_OFF as i32 => LogLevel::Off,
            x if x == sys::VOCARET_LOG_ERROR as i32 => LogLevel::Error,
            x if x == sys::VOCARET_LOG_WARN as i32 => LogLevel::Warn,
            x if x == sys::VOCARET_LOG_INFO as i32 => LogLevel::Info,
            _ => LogLevel::Debug,
        }
    }

    #[cfg(feature = "log")]
    pub(crate) fn to_log(self) -> Option<log::Level> {
        match self {
            LogLevel::Off => None,
            LogLevel::Error => Some(log::Level::Error),
            LogLevel::Warn => Some(log::Level::Warn),
            LogLevel::Info => Some(log::Level::Info),
            LogLevel::Debug => Some(log::Level::Debug),
        }
    }
}

/// Voice activity detection / endpointing (`vocaret_vad_mode`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum VadMode {
    /// Silero: the copy built into the library (v6.2.0), or the one at
    /// `EngineConfig::vad_model_path`. Builds without whisper.cpp, and
    /// fake-backend sessions without a VAD path, use the energy VAD.
    #[default]
    Auto,
    Energy,
    /// Error at open if the engine has no VAD model.
    Silero,
    /// No endpointing: everything pushed until `finish` or `flush` is one
    /// utterance (push-to-talk). Still cut at `max_utterance_ms`.
    Off,
}

impl VadMode {
    pub(crate) fn to_c(self) -> i32 {
        (match self {
            VadMode::Auto => sys::VOCARET_VAD_AUTO,
            VadMode::Energy => sys::VOCARET_VAD_ENERGY,
            VadMode::Silero => sys::VOCARET_VAD_SILERO,
            VadMode::Off => sys::VOCARET_VAD_OFF,
        }) as i32
    }
}

/// Decoding quality (`vocaret_quality`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum Quality {
    /// Greedy everywhere.
    Fast,
    /// Greedy partials; finals re-decoded when confidence is low.
    #[default]
    Balanced,
    /// Greedy partials; beam-search finals.
    Accurate,
}

impl Quality {
    pub(crate) fn to_c(self) -> i32 {
        (match self {
            Quality::Fast => sys::VOCARET_QUALITY_FAST,
            Quality::Balanced => sys::VOCARET_QUALITY_BALANCED,
            Quality::Accurate => sys::VOCARET_QUALITY_ACCURATE,
        }) as i32
    }
}

/// What `push_audio` does when the session's input buffer is full
/// (`vocaret_overrun_policy`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum OverrunPolicy {
    /// `push_audio` returns [`Error::Overrun`] and takes nothing.
    #[default]
    Reject,
    /// The oldest unprocessed audio is discarded and an
    /// [`Event::Overrun`](crate::Event::Overrun) is queued.
    DropOldest,
}

impl OverrunPolicy {
    pub(crate) fn to_c(self) -> i32 {
        (match self {
            OverrunPolicy::Reject => sys::VOCARET_OVERRUN_REJECT,
            OverrunPolicy::DropOldest => sys::VOCARET_OVERRUN_DROP_OLDEST,
        }) as i32
    }
}

/// A log sink for native log lines.
///
/// Called from library threads, with the line only borrowed for the call. It
/// must return quickly and must not call back into this crate (the header
/// forbids calling vocaret from the log callback). It is kept alive by the
/// [`Engine`](crate::Engine) until `vocaret_engine_destroy` has returned, after
/// which the library guarantees it is never called again. Panics inside it are
/// caught and discarded.
#[derive(Clone)]
pub struct LogHandler(pub(crate) Arc<LogFn>);

/// The closure type behind a [`LogHandler`].
pub type LogFn = dyn Fn(LogLevel, &str) + Send + Sync;

impl LogHandler {
    /// Wraps a closure.
    pub fn new(f: impl Fn(LogLevel, &str) + Send + Sync + 'static) -> LogHandler {
        LogHandler(Arc::new(f))
    }

    /// Forwards every line to the [`log`] crate under target `"vocaret"`.
    #[cfg(feature = "log")]
    pub fn log_crate() -> LogHandler {
        LogHandler::new(|level, message| {
            if let Some(level) = level.to_log() {
                log::log!(target: "vocaret", level, "{message}");
            }
        })
    }

    pub(crate) fn call(&self, level: LogLevel, message: &str) {
        (self.0)(level, message)
    }
}

impl From<Arc<LogFn>> for LogHandler {
    fn from(f: Arc<LogFn>) -> LogHandler {
        LogHandler(f)
    }
}

impl fmt::Debug for LogHandler {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("LogHandler(..)")
    }
}

impl PartialEq for LogHandler {
    fn eq(&self, other: &Self) -> bool {
        Arc::as_ptr(&self.0).cast::<()>() == Arc::as_ptr(&other.0).cast::<()>()
    }
}

/// Engine-wide settings (`vocaret_engine_config`).
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default, deny_unknown_fields))]
#[non_exhaustive]
pub struct EngineConfig {
    /// Compute threads per decode. 0 = the physical core count, at most 8. Max 64.
    /// Lower it to leave cores free for the host; under contention a decode
    /// slows down in proportion.
    pub num_threads: u32,
    /// Decode worker threads, i.e. how many sessions decode at once.
    /// 0 = 1. Max 8. Worst-case compute threads = `num_threads * max_parallel_decodes`.
    pub max_parallel_decodes: u32,
    /// Open sessions allowed at once. 0 = 16.
    pub max_sessions: u32,
    /// Cap on accounted memory (weights + decode states + session buffers). 0 = unlimited.
    pub memory_budget_bytes: u64,
    pub gpu: GpuMode,
    /// Device index for [`GpuMode::Auto`].
    pub gpu_device: i32,
    /// Overrides the Silero VAD model built into the library (ggml file).
    /// `None` = the built-in Silero v6.2.0; no VAD file is needed.
    pub vad_model_path: Option<PathBuf>,
    pub log_level: LogLevel,
    /// Receives native log lines. `None` = no logging. Not serialized.
    #[cfg_attr(feature = "serde", serde(skip))]
    pub log: Option<LogHandler>,
}

impl EngineConfig {
    pub fn new() -> EngineConfig {
        EngineConfig::default()
    }

    /// Compute threads per decode (0 = the physical core count, at most 8).
    /// Lower it when the host runs other heavy work on the same cores.
    pub fn with_num_threads(mut self, n: u32) -> Self {
        self.num_threads = n;
        self
    }

    /// Caps accounted memory (0 = unlimited). Loads and sessions that would
    /// exceed it fail with [`Error::BudgetExceeded`](crate::Error::BudgetExceeded).
    pub fn with_memory_budget(mut self, bytes: u64) -> Self {
        self.memory_budget_bytes = bytes;
        self
    }

    /// Sets the log sink and level.
    pub fn with_log(mut self, level: LogLevel, f: impl Fn(LogLevel, &str) + Send + Sync + 'static) -> Self {
        self.log_level = level;
        self.log = Some(LogHandler::new(f));
        self
    }

    /// Sets the log sink and level from a ready-made [`LogHandler`], for
    /// example `LogHandler::log_crate()` (feature `log`).
    pub fn with_log_handler(mut self, level: LogLevel, handler: LogHandler) -> Self {
        self.log_level = level;
        self.log = Some(handler);
        self
    }

    /// How many sessions decode at once (0 = 1, at most 8). Each decode uses
    /// `num_threads` compute threads.
    pub fn with_max_parallel_decodes(mut self, n: u32) -> Self {
        self.max_parallel_decodes = n;
        self
    }

    /// Starts from `base` (the native init values) and overrides every field.
    /// `log_fn`/`log_user` are left NULL; the engine fills them in.
    pub(crate) fn to_raw(&self, base: sys::vocaret_engine_config) -> Result<RawEngineConfig> {
        let vad = match &self.vad_model_path {
            None => None,
            Some(p) => {
                let s = p
                    .to_str()
                    .ok_or_else(|| Error::InvalidRequest { message: "vad_model_path is not valid UTF-8".into() })?;
                opt_cstring("vad_model_path", s)?
            }
        };
        let mut raw = base;
        raw.num_threads = self.num_threads;
        raw.max_parallel_decodes = self.max_parallel_decodes;
        raw.max_sessions = self.max_sessions;
        raw.memory_budget_bytes = self.memory_budget_bytes;
        raw.gpu = self.gpu.to_c();
        raw.gpu_device = self.gpu_device;
        raw.vad_model_path = ptr_or_null(&vad);
        raw.log_fn = None;
        raw.log_user = core::ptr::null_mut();
        raw.log_level = self.log_level.to_c();
        Ok(RawEngineConfig { raw, _vad: vad })
    }
}

pub(crate) struct RawEngineConfig {
    pub(crate) raw: sys::vocaret_engine_config,
    _vad: Option<CString>,
}

/// A model to load (`vocaret_model_config`).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default, deny_unknown_fields))]
#[non_exhaustive]
pub struct ModelConfig {
    /// Caller-chosen, 1..63 bytes, unique within the engine. Sessions name it.
    pub id: String,
    /// Model file. Paths starting with `fake:` select the core's built-in fake
    /// backend (for tests).
    pub path: String,
    /// Run a short dummy decode after load (`VOCARET_MODEL_FLAG_WARMUP`).
    pub warmup: bool,
}

impl ModelConfig {
    pub fn new(id: impl Into<String>, path: impl Into<String>) -> ModelConfig {
        ModelConfig { id: id.into(), path: path.into(), warmup: false }
    }

    /// Run a short dummy decode after loading, so the first real decode does
    /// not pay for one-time setup.
    pub fn with_warmup(mut self, on: bool) -> Self {
        self.warmup = on;
        self
    }

    pub(crate) fn to_raw(&self, base: sys::vocaret_model_config) -> Result<RawModelConfig> {
        let id = cstring("id", &self.id)?;
        let path = cstring("path", &self.path)?;
        let mut raw = base;
        if self.warmup {
            raw.flags |= sys::VOCARET_MODEL_FLAG_WARMUP;
        } else {
            raw.flags &= !sys::VOCARET_MODEL_FLAG_WARMUP;
        }
        raw.id = id.as_ptr();
        raw.path = path.as_ptr();
        Ok(RawModelConfig { raw, _id: id, _path: path })
    }
}

pub(crate) struct RawModelConfig {
    pub(crate) raw: sys::vocaret_model_config,
    _id: CString,
    _path: CString,
}

/// What the host knows that the recogniser does not (`vocaret_context`).
/// Cheap to replace between utterances with
/// [`Session::set_context`](crate::Session::set_context).
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default, deny_unknown_fields))]
#[non_exhaustive]
pub struct Context {
    /// Text immediately before the caret (the draft so far). Only the tail
    /// that fits the prompt budget is used.
    pub preceding_text: String,
    /// Terms the user is likely to say, written as they should appear.
    pub vocabulary: Vec<String>,
    /// Logit boost for tokens continuing a vocabulary term. 0 = library
    /// default, negative = prompt-only biasing (no logit boost).
    pub vocabulary_boost: f32,
}

impl Context {
    pub fn new() -> Context {
        Context::default()
    }

    pub fn with_preceding_text(mut self, text: impl Into<String>) -> Self {
        self.preceding_text = text.into();
        self
    }

    pub fn with_vocabulary<I, S>(mut self, terms: I) -> Self
    where
        I: IntoIterator<Item = S>,
        S: Into<String>,
    {
        self.vocabulary = terms.into_iter().map(Into::into).collect();
        self
    }

    pub(crate) fn to_raw(&self, base: sys::vocaret_context) -> Result<RawContext> {
        let preceding = opt_cstring("context.preceding_text", &self.preceding_text)?;
        let vocab =
            self.vocabulary.iter().map(|t| cstring("context.vocabulary", t)).collect::<Result<Vec<CString>>>()?;
        let ptrs: Vec<*const c_char> = vocab.iter().map(|c| c.as_ptr()).collect();
        let mut raw = base;
        raw.vocabulary_count = count_u32("context.vocabulary", ptrs.len())?;
        raw.vocabulary = if ptrs.is_empty() { core::ptr::null() } else { ptrs.as_ptr() };
        raw.preceding_text = ptr_or_null(&preceding);
        raw.vocabulary_boost = self.vocabulary_boost;
        Ok(RawContext { raw, _preceding: preceding, _vocab: vocab, _ptrs: ptrs })
    }
}

/// Owns everything the pointers inside `raw` point at. Vec/CString heap
/// buffers don't move when this struct moves, so `raw` stays valid.
pub(crate) struct RawContext {
    pub(crate) raw: sys::vocaret_context,
    _preceding: Option<CString>,
    _vocab: Vec<CString>,
    _ptrs: Vec<*const c_char>,
}

/// One dictation stream's settings (`vocaret_session_config`).
#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default, deny_unknown_fields))]
#[non_exhaustive]
pub struct SessionConfig {
    /// Id of a loaded model.
    pub model_id: String,
    /// Hz, mono, 8000..192000. 0 = 16000.
    pub input_sample_rate: u32,
    /// ISO-639-1 allow-list, e.g. `["en", "de"]`. One entry pins the language;
    /// several enable per-utterance choice restricted to this set. Empty = `en`.
    pub languages: Vec<String>,
    /// Starting assumption when several languages are allowed. `None` = first.
    pub initial_language: Option<String>,
    /// Emit [`Event::Partial`](crate::Event::Partial)s. `false` = finals only.
    pub partials: bool,
    /// Minimum gap between partial decodes. 0 = 300.
    pub partial_interval_ms: u32,
    /// Trailing silence that ends an utterance. 0 = 650.
    pub endpoint_silence_ms: u32,
    /// Shorter bursts are ignored. 0 = 160.
    pub min_speech_ms: u32,
    /// Audio kept before speech onset. 0 = 240.
    pub pre_roll_ms: u32,
    /// Forced cut. 0 = 24000. Range 2000..28000.
    pub max_utterance_ms: u32,
    pub vad_mode: VadMode,
    /// 0 = default.
    pub vad_threshold: f32,
    pub quality: Quality,
    /// Fill [`Transcript::words`](crate::Transcript::words) on finals.
    pub word_details: bool,
    pub suppress_hallucinations: bool,
    /// Unprocessed input cap. 0 = 30000.
    pub max_buffered_audio_ms: u32,
    pub overrun_policy: OverrunPolicy,
    /// 0 = 64. Minimum 8.
    pub max_queued_events: u32,
    pub context: Context,
    /// Model for PARTIAL decodes (a smaller "draft" model). `None` (or "") =
    /// `model_id`. Commits and finals always use `model_id`. Both must be
    /// loaded and support `languages`; both are referenced by the session.
    /// With a draft model, only committed text settles (`stable_bytes`).
    pub partial_model_id: Option<String>,
    /// Phrase commits: a pause this long inside an utterance commits the
    /// phrase before it (decoded in the background with `model_id`).
    pub commit_pause: CommitPause,
    /// Speech required in the current phrase before a pause may commit it.
    /// `None` = library default (2000). Range 500..20000; `Some(0)` is
    /// rejected (0 is the C "default" sentinel: use `None`).
    pub commit_min_speech_ms: Option<u32>,
    /// Rule-based cleanup of the text (fillers, stutters, ...). On by default:
    /// [`Transcript::text`](crate::Transcript::text) is the cleaned text and
    /// `verbatim_text` the decoder's.
    pub cleanup: Cleanup,
    /// Endpoint silence while the text so far does not end a sentence, so a
    /// thinking pause mid-sentence does not end the utterance.
    pub endpoint_open_silence: EndpointOpenSilence,
}

/// `commit_pause_ms` of `vocaret_session_config`.
///
/// Serializes as `"default"`, `"off"` or `{"millis": 300}`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum CommitPause {
    /// The library default: no pause commits. They are opt-in because each
    /// committed phrase is decoded without the audio around it, which costs
    /// accuracy (measured: 0.5 to 2.6 points of word error rate).
    #[default]
    Default,
    /// No pause commits (the `max_utterance_ms` cut still commits).
    Off,
    /// Explicit pause, any model: 100 ..= `endpoint_silence_ms - 1`.
    Millis(u32),
}

impl CommitPause {
    pub(crate) fn to_c(self) -> Result<u32> {
        match self {
            CommitPause::Default => Ok(0),
            CommitPause::Off => Ok(sys::VOCARET_COMMIT_OFF),
            CommitPause::Millis(ms) if ms == 0 || ms == sys::VOCARET_COMMIT_OFF => Err(Error::InvalidRequest {
                message: format!(
                    "commit_pause Millis({ms}) is a sentinel; use CommitPause::Default or CommitPause::Off"
                ),
            }),
            CommitPause::Millis(ms) => Ok(ms),
        }
    }
}

/// `endpoint_open_silence_ms` of `vocaret_session_config`: how long the
/// engine waits when the latest decode does not end a sentence.
///
/// Serializes as `"default"`, `"off"` or `{"millis": 1500}`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum EndpointOpenSilence {
    /// 1000 ms (at least `endpoint_silence_ms`).
    #[default]
    Default,
    /// Always use `endpoint_silence_ms`, whatever the text says.
    Off,
    /// Explicit: `endpoint_silence_ms ..= 10000`.
    Millis(u32),
}

impl EndpointOpenSilence {
    pub(crate) fn to_c(self) -> Result<u32> {
        match self {
            EndpointOpenSilence::Default => Ok(0),
            EndpointOpenSilence::Off => Ok(sys::VOCARET_ENDPOINT_OPEN_OFF),
            EndpointOpenSilence::Millis(ms) if ms == 0 || ms == sys::VOCARET_ENDPOINT_OPEN_OFF => {
                Err(Error::InvalidRequest {
                    message: format!(
                        "endpoint_open_silence Millis({ms}) is a sentinel; use EndpointOpenSilence::Default or Off"
                    ),
                })
            }
            EndpointOpenSilence::Millis(ms) => Ok(ms),
        }
    }
}

/// Individual cleanup rules (`VOCARET_CLEANUP_*`). FINALs get every enabled
/// rule; PARTIALs only `fillers`, `hygiene` and `spoken_punctuation` (rules
/// that never change settled text). Missing fields deserialize as `false`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default, deny_unknown_fields))]
#[non_exhaustive]
pub struct CleanupFlags {
    /// uh, um, erm, hmm, mhm; German äh, ähm, öh, öhm, hm.
    pub fillers: bool,
    /// Stutters and restarts: "I I think", "we should we should go".
    pub repeats: bool,
    /// Punctuation and sentence-start capitals after removals.
    pub hygiene: bool,
    /// "to Tom, no wait, to Jerry" -> "to Jerry"; "30 seconds, sorry, 60
    /// seconds" -> "60 seconds". A correction spoken as its own utterance
    /// replaces the previous final ([`Join::Replace`](crate::Join::Replace)).
    pub self_correction: bool,
    /// Opt-in: "comma", "new line" -> `,`, line break.
    pub spoken_punctuation: bool,
    /// Opt-in: number words to digits, "percent" -> `%`.
    pub numbers: bool,
    /// "src slash app dot tsx" -> `src/app.tsx`, "dash dash watch" ->
    /// `--watch`, "dash m" -> `-m`, "slash compact" -> `/compact`.
    pub spoken_symbols: bool,
    /// Voice commands spoken as a sentence of their own ("Replace X with Y.",
    /// "New line.", "Make that a list.", "Send it.") come back as
    /// [`Transcript::command`](crate::Transcript::command) instead of text;
    /// "new line" / "bullet point" between sentences format the text.
    pub commands: bool,
}

impl CleanupFlags {
    /// The library default: fillers, repeats, hygiene, self-correction,
    /// spoken symbols, commands.
    pub const DEFAULT: CleanupFlags = CleanupFlags {
        fillers: true,
        repeats: true,
        hygiene: true,
        self_correction: true,
        spoken_punctuation: false,
        numbers: false,
        spoken_symbols: true,
        commands: true,
    };
    /// Every rule.
    pub const ALL: CleanupFlags = CleanupFlags {
        fillers: true,
        repeats: true,
        hygiene: true,
        self_correction: true,
        spoken_punctuation: true,
        numbers: true,
        spoken_symbols: true,
        commands: true,
    };
    /// No rule.
    pub const NONE: CleanupFlags = CleanupFlags {
        fillers: false,
        repeats: false,
        hygiene: false,
        self_correction: false,
        spoken_punctuation: false,
        numbers: false,
        spoken_symbols: false,
        commands: false,
    };

    /// Returns a copy with `fillers` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_fillers(mut self, on: bool) -> Self {
        self.fillers = on;
        self
    }

    /// Returns a copy with `repeats` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_repeats(mut self, on: bool) -> Self {
        self.repeats = on;
        self
    }

    /// Returns a copy with `hygiene` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_hygiene(mut self, on: bool) -> Self {
        self.hygiene = on;
        self
    }

    /// Returns a copy with `self_correction` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_self_correction(mut self, on: bool) -> Self {
        self.self_correction = on;
        self
    }

    /// Returns a copy with `spoken_punctuation` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_spoken_punctuation(mut self, on: bool) -> Self {
        self.spoken_punctuation = on;
        self
    }

    /// Returns a copy with `numbers` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_numbers(mut self, on: bool) -> Self {
        self.numbers = on;
        self
    }

    /// Returns a copy with `spoken_symbols` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_spoken_symbols(mut self, on: bool) -> Self {
        self.spoken_symbols = on;
        self
    }

    /// Returns a copy with `commands` set (the struct is `#[non_exhaustive]`, so
    /// other crates build values from the constants with these).
    pub const fn with_commands(mut self, on: bool) -> Self {
        self.commands = on;
        self
    }

    /// The `VOCARET_CLEANUP_*` rule bits.
    pub fn bits(self) -> u32 {
        let mut b = 0;
        for (on, bit) in [
            (self.fillers, sys::VOCARET_CLEANUP_FILLERS),
            (self.repeats, sys::VOCARET_CLEANUP_REPEATS),
            (self.hygiene, sys::VOCARET_CLEANUP_HYGIENE),
            (self.self_correction, sys::VOCARET_CLEANUP_SELF_CORRECTION),
            (self.spoken_punctuation, sys::VOCARET_CLEANUP_SPOKEN_PUNCTUATION),
            (self.numbers, sys::VOCARET_CLEANUP_NUMBERS),
            (self.spoken_symbols, sys::VOCARET_CLEANUP_SPOKEN_SYMBOLS),
            (self.commands, sys::VOCARET_CLEANUP_COMMANDS),
        ] {
            if on {
                b |= bit;
            }
        }
        b
    }

    fn from_rule_bits(b: u32) -> CleanupFlags {
        CleanupFlags {
            fillers: b & sys::VOCARET_CLEANUP_FILLERS != 0,
            repeats: b & sys::VOCARET_CLEANUP_REPEATS != 0,
            hygiene: b & sys::VOCARET_CLEANUP_HYGIENE != 0,
            self_correction: b & sys::VOCARET_CLEANUP_SELF_CORRECTION != 0,
            spoken_punctuation: b & sys::VOCARET_CLEANUP_SPOKEN_PUNCTUATION != 0,
            numbers: b & sys::VOCARET_CLEANUP_NUMBERS != 0,
            spoken_symbols: b & sys::VOCARET_CLEANUP_SPOKEN_SYMBOLS != 0,
            commands: b & sys::VOCARET_CLEANUP_COMMANDS != 0,
        }
    }
}

const CLEANUP_RULE_BITS: u32 = sys::VOCARET_CLEANUP_FILLERS
    | sys::VOCARET_CLEANUP_REPEATS
    | sys::VOCARET_CLEANUP_HYGIENE
    | sys::VOCARET_CLEANUP_SELF_CORRECTION
    | sys::VOCARET_CLEANUP_SPOKEN_PUNCTUATION
    | sys::VOCARET_CLEANUP_NUMBERS
    | sys::VOCARET_CLEANUP_SPOKEN_SYMBOLS
    | sys::VOCARET_CLEANUP_COMMANDS;

/// The cleanup ("polish") stage: `cleanup` of `vocaret_session_config`.
///
/// Serializes as `"default"`, `"off"`, or the rules as an object, e.g.
/// `{"fillers": true, "repeats": true, "hygiene": true, "numbers": true}`
/// (missing rules are off).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[non_exhaustive]
pub enum Cleanup {
    /// The library default, [`CleanupFlags::DEFAULT`]: fillers, repeats, hygiene,
    /// self-correction, spoken symbols and voice commands. With commands on, a
    /// sentence such as "Send it." arrives as a command on the final instead
    /// of as text; a host that does not apply commands should pass the other
    /// rules explicitly.
    #[default]
    Default,
    /// No cleanup: `text` equals `verbatim_text`.
    Off,
    /// Exactly these rules. All rules off is the same as [`Cleanup::Off`].
    Custom(CleanupFlags),
}

impl Cleanup {
    /// The C value: 0 (default), `VOCARET_CLEANUP_OFF`, or rule bits. Never
    /// combines OFF with rules.
    pub(crate) fn to_c(self) -> Result<u32> {
        Ok(match self {
            Cleanup::Default => 0,
            Cleanup::Off => sys::VOCARET_CLEANUP_OFF,
            Cleanup::Custom(f) if f.bits() == 0 => sys::VOCARET_CLEANUP_OFF,
            Cleanup::Custom(f) => f.bits(),
        })
    }

    /// Parses a C bitmask. Unknown bits, and `VOCARET_CLEANUP_OFF` combined
    /// with rule bits, are [`Error::InvalidRequest`].
    pub fn from_bits(bits: u32) -> Result<Cleanup> {
        if bits == 0 {
            return Ok(Cleanup::Default);
        }
        if bits == sys::VOCARET_CLEANUP_OFF {
            return Ok(Cleanup::Off);
        }
        if bits & sys::VOCARET_CLEANUP_OFF != 0 {
            return Err(Error::InvalidRequest {
                message: format!("cleanup {bits:#x}: VOCARET_CLEANUP_OFF cannot be combined with rules"),
            });
        }
        if bits & !CLEANUP_RULE_BITS != 0 {
            return Err(Error::InvalidRequest {
                message: format!("cleanup {bits:#x}: unknown bits {:#x}", bits & !CLEANUP_RULE_BITS),
            });
        }
        Ok(Cleanup::Custom(CleanupFlags::from_rule_bits(bits)))
    }

    /// The rules this setting enables.
    pub fn flags(self) -> CleanupFlags {
        match self {
            Cleanup::Default => CleanupFlags::DEFAULT,
            Cleanup::Off => CleanupFlags::NONE,
            Cleanup::Custom(f) => f,
        }
    }
}

#[cfg(feature = "serde")]
mod cleanup_serde {
    use super::{Cleanup, CleanupFlags};
    use serde::{de, Deserialize, Deserializer, Serialize, Serializer};

    #[derive(Deserialize)]
    #[serde(untagged)]
    enum Repr {
        Name(String),
        Rules(CleanupFlags),
    }

    impl Serialize for Cleanup {
        fn serialize<S: Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
            match self {
                Cleanup::Default => s.serialize_str("default"),
                Cleanup::Off => s.serialize_str("off"),
                Cleanup::Custom(f) => f.serialize(s),
            }
        }
    }

    impl<'de> Deserialize<'de> for Cleanup {
        fn deserialize<D: Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
            match Repr::deserialize(d)? {
                Repr::Name(n) if n == "default" => Ok(Cleanup::Default),
                Repr::Name(n) if n == "off" => Ok(Cleanup::Off),
                Repr::Name(n) => Err(de::Error::unknown_variant(&n, &["default", "off"])),
                Repr::Rules(f) => Ok(Cleanup::Custom(f)),
            }
        }
    }
}

impl Default for SessionConfig {
    fn default() -> Self {
        SessionConfig {
            model_id: String::new(),
            input_sample_rate: 0,
            languages: Vec::new(),
            initial_language: None,
            partials: true,
            partial_interval_ms: 0,
            endpoint_silence_ms: 0,
            min_speech_ms: 0,
            pre_roll_ms: 0,
            max_utterance_ms: 0,
            vad_mode: VadMode::default(),
            vad_threshold: 0.0,
            quality: Quality::default(),
            word_details: false,
            suppress_hallucinations: true,
            max_buffered_audio_ms: 0,
            overrun_policy: OverrunPolicy::default(),
            max_queued_events: 0,
            context: Context::default(),
            partial_model_id: None,
            commit_pause: CommitPause::Default,
            commit_min_speech_ms: None,
            cleanup: Cleanup::Default,
            endpoint_open_silence: EndpointOpenSilence::Default,
        }
    }
}

/// Sample rate the library uses when `input_sample_rate` is 0.
pub const DEFAULT_SAMPLE_RATE: u32 = 16_000;

impl SessionConfig {
    /// Defaults for the model with this id.
    pub fn new(model_id: impl Into<String>) -> SessionConfig {
        SessionConfig { model_id: model_id.into(), ..SessionConfig::default() }
    }

    /// The effective input sample rate (0 resolves to 16000).
    pub fn sample_rate(&self) -> u32 {
        if self.input_sample_rate == 0 {
            DEFAULT_SAMPLE_RATE
        } else {
            self.input_sample_rate
        }
    }

    /// Sample rate of the audio you will push, in Hz (8000..192000). The
    /// engine resamples; pass whatever the capture device delivers.
    pub fn with_sample_rate(mut self, hz: u32) -> Self {
        self.input_sample_rate = hz;
        self
    }

    /// The languages the user speaks, as ISO-639-1 codes (`["en", "de"]`).
    pub fn with_languages<I, S>(mut self, codes: I) -> Self
    where
        I: IntoIterator<Item = S>,
        S: Into<String>,
    {
        self.languages = codes.into_iter().map(Into::into).collect();
        self
    }

    /// Terms the user is likely to say, written as they should appear
    /// (`context.vocabulary`). Replace them later with
    /// [`Session::set_context`](crate::Session::set_context).
    pub fn with_vocabulary<I, S>(mut self, terms: I) -> Self
    where
        I: IntoIterator<Item = S>,
        S: Into<String>,
    {
        self.context.vocabulary = terms.into_iter().map(Into::into).collect();
        self
    }

    /// Replaces the whole context (preceding text, vocabulary, boost).
    pub fn with_context(mut self, context: Context) -> Self {
        self.context = context;
        self
    }

    /// Which cleanup rules edit the text. See [`Cleanup`].
    pub fn with_cleanup(mut self, cleanup: Cleanup) -> Self {
        self.cleanup = cleanup;
        self
    }

    /// Fill [`Transcript::words`](crate::Transcript::words) on finals:
    /// timings, confidence, and which words were corrected or removed.
    pub fn with_word_details(mut self, on: bool) -> Self {
        self.word_details = on;
        self
    }

    /// `false` = finals only, no live text while the user speaks.
    pub fn with_partials(mut self, on: bool) -> Self {
        self.partials = on;
        self
    }

    /// How the end of an utterance is detected. See [`VadMode`].
    pub fn with_vad_mode(mut self, mode: VadMode) -> Self {
        self.vad_mode = mode;
        self
    }

    /// What happens when audio arrives faster than it is consumed.
    pub fn with_overrun_policy(mut self, policy: OverrunPolicy) -> Self {
        self.overrun_policy = policy;
        self
    }

    /// Trailing silence that ends an utterance, in milliseconds (0 = 650).
    pub fn with_endpoint_silence_ms(mut self, ms: u32) -> Self {
        self.endpoint_silence_ms = ms;
        self
    }

    /// The longer wait while the text so far does not end a sentence. See
    /// [`EndpointOpenSilence`].
    pub fn with_endpoint_open_silence(mut self, silence: EndpointOpenSilence) -> Self {
        self.endpoint_open_silence = silence;
        self
    }

    /// The language assumed for the first utterance when several are allowed.
    pub fn with_initial_language(mut self, code: impl Into<String>) -> Self {
        self.initial_language = Some(code.into());
        self
    }

    /// Speed against accuracy. See [`Quality`].
    pub fn with_quality(mut self, quality: Quality) -> Self {
        self.quality = quality;
        self
    }

    /// Push-to-talk: no automatic endpointing ([`VadMode::Off`]). Everything
    /// pushed between key press and release is one utterance; call
    /// [`Session::flush`](crate::Session::flush) on release and wait for
    /// [`Event::Flushed`](crate::Event::Flushed).
    pub fn push_to_talk(mut self) -> Self {
        self.vad_mode = VadMode::Off;
        self
    }

    pub(crate) fn to_raw(&self, base: sys::vocaret_session_config) -> Result<RawSessionConfig> {
        let model_id = cstring("model_id", &self.model_id)?;
        // One code per entry: "en,de" in a single entry is a mistake the C
        // list would silently accept as two languages.
        let mut codes = Vec::with_capacity(self.languages.len());
        for code in &self.languages {
            let code = code.trim();
            if code.is_empty() || code.contains(',') {
                return Err(Error::InvalidRequest {
                    message: format!("languages: {code:?} is not one language code (give each language as its own entry)"),
                });
            }
            codes.push(code);
        }
        let languages = opt_cstring("languages", &codes.join(","))?;
        let initial = match &self.initial_language {
            Some(l) => opt_cstring("initial_language", l)?,
            None => None,
        };
        let context = self.context.to_raw(base.context)?;
        let partial_model = match &self.partial_model_id {
            Some(id) => opt_cstring("partial_model_id", id)?,
            None => None,
        };
        let commit_pause_ms = self.commit_pause.to_c()?;
        let mut raw = base;
        raw.input_sample_rate = self.input_sample_rate;
        raw.model_id = model_id.as_ptr();
        raw.languages = ptr_or_null(&languages);
        raw.initial_language = ptr_or_null(&initial);
        raw.partials = i32::from(self.partials);
        raw.partial_interval_ms = self.partial_interval_ms;
        raw.endpoint_silence_ms = self.endpoint_silence_ms;
        raw.min_speech_ms = self.min_speech_ms;
        raw.pre_roll_ms = self.pre_roll_ms;
        raw.max_utterance_ms = self.max_utterance_ms;
        raw.vad_mode = self.vad_mode.to_c();
        raw.vad_threshold = self.vad_threshold;
        raw.quality = self.quality.to_c();
        raw.word_details = i32::from(self.word_details);
        raw.suppress_hallucinations = i32::from(self.suppress_hallucinations);
        raw.max_buffered_audio_ms = self.max_buffered_audio_ms;
        raw.overrun_policy = self.overrun_policy.to_c();
        raw.max_queued_events = self.max_queued_events;
        raw.context = context.raw;
        raw.partial_model_id = ptr_or_null(&partial_model);
        raw.commit_pause_ms = commit_pause_ms;
        raw.commit_min_speech_ms = match self.commit_min_speech_ms {
            None => 0,
            Some(0) => {
                return Err(Error::InvalidRequest {
                    message: "commit_min_speech_ms Some(0) is the C default sentinel; use None for the default".into(),
                })
            }
            Some(ms) => ms,
        };
        raw.cleanup = self.cleanup.to_c()?;
        raw.endpoint_open_silence_ms = self.endpoint_open_silence.to_c()?;
        Ok(RawSessionConfig {
            raw,
            _model_id: model_id,
            _languages: languages,
            _initial: initial,
            _partial_model: partial_model,
            _context: context,
        })
    }
}

pub(crate) struct RawSessionConfig {
    pub(crate) raw: sys::vocaret_session_config,
    _model_id: CString,
    _languages: Option<CString>,
    _initial: Option<CString>,
    _partial_model: Option<CString>,
    _context: RawContext,
}

/// Native init values, fetched through the C `*_init` functions.
#[cfg(not(feature = "no-link"))]
pub(crate) mod init {
    use core::mem::MaybeUninit;
    use vocaret_sys as sys;

    pub(crate) fn engine_config() -> sys::vocaret_engine_config {
        let mut v = MaybeUninit::<sys::vocaret_engine_config>::zeroed();
        // SAFETY: the init function fully initialises the struct it is given;
        // it was zeroed first, so even a partial init leaves valid bytes
        // (NULL pointers, None fn pointers, zero integers).
        unsafe {
            sys::vocaret_engine_config_init(v.as_mut_ptr());
            v.assume_init()
        }
    }

    pub(crate) fn model_config() -> sys::vocaret_model_config {
        let mut v = MaybeUninit::<sys::vocaret_model_config>::zeroed();
        // SAFETY: as in engine_config.
        unsafe {
            sys::vocaret_model_config_init(v.as_mut_ptr());
            v.assume_init()
        }
    }

    pub(crate) fn context() -> sys::vocaret_context {
        let mut v = MaybeUninit::<sys::vocaret_context>::zeroed();
        // SAFETY: as in engine_config.
        unsafe {
            sys::vocaret_context_init(v.as_mut_ptr());
            v.assume_init()
        }
    }

    pub(crate) fn session_config() -> sys::vocaret_session_config {
        let mut v = MaybeUninit::<sys::vocaret_session_config>::zeroed();
        // SAFETY: as in engine_config.
        let mut c = unsafe {
            sys::vocaret_session_config_init(v.as_mut_ptr());
            v.assume_init()
        };
        // The header does not say whether session_config_init also
        // initialises the nested context; make sure it is versioned.
        if c.context.struct_size == 0 {
            c.context = context();
        }
        c
    }
}

/// Without the native library there are no init functions; these zeroed
/// structs with `struct_size` set keep the crate type-checking. They are never
/// handed to C (no C function can be called without linking).
#[cfg(feature = "no-link")]
#[allow(dead_code)]
pub(crate) mod init {
    use core::mem::{size_of, MaybeUninit};
    use vocaret_sys as sys;

    macro_rules! zeroed {
        ($name:ident, $ty:ty) => {
            pub(crate) fn $name() -> $ty {
                // SAFETY: every field of these C structs (integers, floats,
                // raw pointers, Option<fn>) is valid when all-zero.
                let mut v: $ty = unsafe { MaybeUninit::<$ty>::zeroed().assume_init() };
                v.struct_size = size_of::<$ty>() as u32;
                v
            }
        };
    }
    zeroed!(engine_config, sys::vocaret_engine_config);
    zeroed!(model_config, sys::vocaret_model_config);
    zeroed!(context, sys::vocaret_context);
    pub(crate) fn session_config() -> sys::vocaret_session_config {
        // SAFETY: as above.
        let mut v: sys::vocaret_session_config =
            unsafe { MaybeUninit::<sys::vocaret_session_config>::zeroed().assume_init() };
        v.struct_size = size_of::<sys::vocaret_session_config>() as u32;
        v.context = context();
        v
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    // SAFETY (for the reads below): pointers come from the Raw* holders, which
    // are alive for the whole test.
    use core::ffi::CStr;

    fn s(p: *const c_char) -> Option<String> {
        if p.is_null() {
            None
        } else {
            // SAFETY: non-NULL pointer into a live CString owned by the holder.
            Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned())
        }
    }

    #[test]
    fn session_config_to_raw() {
        let mut c = SessionConfig::new("base.en");
        c.languages = vec!["en".into(), "de".into()];
        c.initial_language = Some("de".into());
        c.partials = false;
        c.quality = Quality::Accurate;
        c.vad_mode = VadMode::Off;
        c.overrun_policy = OverrunPolicy::DropOldest;
        c.context = Context::new().with_preceding_text("hello").with_vocabulary(["kubectl", "useState"]);
        c.context.vocabulary_boost = 2.5;
        let r = c.to_raw(init::session_config()).unwrap();
        assert_eq!(s(r.raw.model_id).as_deref(), Some("base.en"));
        assert_eq!(s(r.raw.languages).as_deref(), Some("en,de"));
        assert_eq!(s(r.raw.initial_language).as_deref(), Some("de"));
        assert_eq!(r.raw.partials, 0);
        assert_eq!(r.raw.quality, sys::VOCARET_QUALITY_ACCURATE as i32);
        assert_eq!(r.raw.vad_mode, sys::VOCARET_VAD_OFF as i32);
        assert_eq!(r.raw.overrun_policy, sys::VOCARET_OVERRUN_DROP_OLDEST as i32);
        assert_eq!(r.raw.context.vocabulary_count, 2);
        assert_eq!(r.raw.context.vocabulary_boost, 2.5);
        assert_eq!(s(r.raw.context.preceding_text).as_deref(), Some("hello"));
        // SAFETY: vocabulary points at 2 live pointers.
        let second = unsafe { *r.raw.context.vocabulary.add(1) };
        assert_eq!(s(second).as_deref(), Some("useState"));
        assert_eq!(r.raw.context.struct_size as usize, core::mem::size_of::<sys::vocaret_context>());
    }

    #[test]
    fn empty_strings_become_null() {
        let r = SessionConfig::new("m").to_raw(init::session_config()).unwrap();
        assert!(r.raw.languages.is_null());
        assert!(r.raw.initial_language.is_null());
        assert!(r.raw.context.preceding_text.is_null());
        assert!(r.raw.context.vocabulary.is_null());
        assert_eq!(r.raw.context.vocabulary_count, 0);
    }

    #[test]
    fn interior_nul_is_reported_with_field() {
        let mut c = SessionConfig::new("m");
        c.context.vocabulary = vec!["a\0b".into()];
        match c.to_raw(init::session_config()) {
            Err(Error::InteriorNul { field }) => assert_eq!(field, "context.vocabulary"),
            Err(other) => panic!("{other:?}"),
            Ok(_) => panic!("expected error"),
        }
        assert!(matches!(ModelConfig::new("a\0", "p").to_raw(init::model_config()), Err(Error::InteriorNul { .. })));
    }

    #[test]
    fn model_config_flags() {
        let mut m = ModelConfig::new("id", "fake:");
        m.warmup = true;
        let r = m.to_raw(init::model_config()).unwrap();
        assert_eq!(r.raw.flags & sys::VOCARET_MODEL_FLAG_WARMUP, sys::VOCARET_MODEL_FLAG_WARMUP);
        m.warmup = false;
        let r = m.to_raw(init::model_config()).unwrap();
        assert_eq!(r.raw.flags & sys::VOCARET_MODEL_FLAG_WARMUP, 0);
    }

    #[test]
    fn engine_config_to_raw() {
        let mut e = EngineConfig::new();
        e.num_threads = 4;
        e.max_parallel_decodes = 2;
        e.gpu = GpuMode::Off;
        e.vad_model_path = Some(PathBuf::from("silero.bin"));
        e.log_level = LogLevel::Debug;
        let r = e.to_raw(init::engine_config()).unwrap();
        assert_eq!(r.raw.num_threads, 4);
        assert_eq!(r.raw.max_parallel_decodes, 2);
        assert_eq!(r.raw.gpu, sys::VOCARET_GPU_OFF as i32);
        assert_eq!(r.raw.log_level, sys::VOCARET_LOG_DEBUG as i32);
        assert_eq!(s(r.raw.vad_model_path).as_deref(), Some("silero.bin"));
        assert!(r.raw.log_fn.is_none());
    }

    #[test]
    fn log_level_from_unknown_c_value() {
        assert_eq!(LogLevel::from_c(0), LogLevel::Off);
        assert_eq!(LogLevel::from_c(2), LogLevel::Warn);
        assert_eq!(LogLevel::from_c(99), LogLevel::Debug);
        assert_eq!(LogLevel::from_c(-1), LogLevel::Debug);
    }

    #[test]
    fn sample_rate_resolution() {
        assert_eq!(SessionConfig::new("m").sample_rate(), 16_000);
        let mut c = SessionConfig::new("m");
        c.input_sample_rate = 48_000;
        assert_eq!(c.sample_rate(), 48_000);
    }

    #[test]
    fn log_handler_eq_is_identity() {
        let a = LogHandler::new(|_, _| {});
        let b = a.clone();
        let c = LogHandler::new(|_, _| {});
        assert_eq!(a, b);
        assert_ne!(a, c);
        assert_eq!(format!("{a:?}"), "LogHandler(..)");
    }

    /// A base struct whose every byte is garbage except `struct_size`, so a
    /// field that `to_raw` forgot to write shows up as a mismatch.
    fn poisoned<T>() -> T {
        let mut v = core::mem::MaybeUninit::<T>::uninit();
        // SAFETY: every field of these C structs is an integer, float, raw
        // pointer or Option<fn> (non-null garbage is a valid Some for the
        // purpose of being overwritten; it is never called or dereferenced).
        unsafe {
            core::ptr::write_bytes(v.as_mut_ptr().cast::<u8>(), 0x5A, core::mem::size_of::<T>());
            v.assume_init()
        }
    }

    fn session_fields(x: &sys::vocaret_session_config) -> impl PartialEq + core::fmt::Debug {
        (
            (
                x.input_sample_rate,
                x.partials,
                x.partial_interval_ms,
                x.endpoint_silence_ms,
                x.min_speech_ms,
                x.pre_roll_ms,
                x.max_utterance_ms,
            ),
            (x.vad_mode, x.vad_threshold.to_bits(), x.quality, x.word_details, x.suppress_hallucinations),
            (x.max_buffered_audio_ms, x.overrun_policy, x.max_queued_events),
            (x.languages.is_null(), x.initial_language.is_null(), x.partial_model_id.is_null()),
            (x.commit_pause_ms, x.commit_min_speech_ms, x.cleanup, x.endpoint_open_silence_ms),
            (
                x.context.vocabulary_count,
                x.context.vocabulary.is_null(),
                x.context.preceding_text.is_null(),
                x.context.vocabulary_boost.to_bits(),
            ),
        )
    }

    fn engine_fields(x: &sys::vocaret_engine_config) -> impl PartialEq + core::fmt::Debug {
        (
            (x.num_threads, x.max_parallel_decodes, x.max_sessions, x.memory_budget_bytes),
            (x.gpu, x.gpu_device, x.log_level, x.vad_model_path.is_null(), x.log_fn.is_none(), x.log_user.is_null()),
        )
    }

    #[test]
    fn to_raw_writes_every_field() {
        // Against poisoned bases, the Rust defaults produce the documented
        // native defaults (README "Configuration reference").
        let mut base: sys::vocaret_session_config = poisoned();
        base.context = poisoned();
        let r = SessionConfig::new("m").to_raw(base).unwrap().raw;
        let mut want = init::session_config();
        want.partials = 1;
        want.quality = sys::VOCARET_QUALITY_BALANCED as i32;
        want.suppress_hallucinations = 1;
        assert_eq!(session_fields(&r), session_fields(&want));

        let r = EngineConfig::default().to_raw(poisoned()).unwrap().raw;
        let mut want = init::engine_config();
        want.gpu = sys::VOCARET_GPU_AUTO as i32;
        want.log_level = sys::VOCARET_LOG_WARN as i32;
        assert_eq!(engine_fields(&r), engine_fields(&want));
    }

    #[test]
    fn cleanup_and_endpoint_open_to_c() {
        assert_eq!(Cleanup::Default.to_c().unwrap(), 0);
        assert_eq!(Cleanup::Off.to_c().unwrap(), sys::VOCARET_CLEANUP_OFF);
        assert_eq!(Cleanup::Custom(CleanupFlags::DEFAULT).to_c().unwrap(), sys::VOCARET_CLEANUP_DEFAULT);
        assert_eq!(Cleanup::Custom(CleanupFlags::NONE).to_c().unwrap(), sys::VOCARET_CLEANUP_OFF);
        assert_eq!(Cleanup::Custom(CleanupFlags::ALL).to_c().unwrap(), 0xff);
        for bits in [0u32, 0x01, 0x07, 0x3f, 0x28, 0x4f, 0x7f, 0xcf, 0xff, sys::VOCARET_CLEANUP_OFF] {
            let c = Cleanup::from_bits(bits).unwrap();
            assert_eq!(Cleanup::from_bits(c.to_c().unwrap()).unwrap(), c, "{bits:#x}");
            if bits != 0 {
                assert_eq!(c.to_c().unwrap(), bits);
            }
        }
        assert!(matches!(Cleanup::from_bits(0x8000_0001), Err(Error::InvalidRequest { .. })));
        assert!(matches!(Cleanup::from_bits(0x100), Err(Error::InvalidRequest { .. })));
        assert_eq!(Cleanup::Default.flags(), CleanupFlags::DEFAULT);

        assert_eq!(EndpointOpenSilence::Default.to_c().unwrap(), 0);
        assert_eq!(EndpointOpenSilence::Off.to_c().unwrap(), sys::VOCARET_ENDPOINT_OPEN_OFF);
        assert_eq!(EndpointOpenSilence::Millis(1500).to_c().unwrap(), 1500);
        for bad in [0, u32::MAX] {
            assert!(matches!(EndpointOpenSilence::Millis(bad).to_c(), Err(Error::InvalidRequest { .. })));
        }
        let mut c = SessionConfig::new("m");
        c.cleanup = Cleanup::Custom(CleanupFlags { numbers: true, ..CleanupFlags::NONE });
        c.endpoint_open_silence = EndpointOpenSilence::Millis(2000);
        let r = c.to_raw(init::session_config()).unwrap();
        assert_eq!((r.raw.cleanup, r.raw.endpoint_open_silence_ms), (sys::VOCARET_CLEANUP_NUMBERS, 2000));
        c.endpoint_open_silence = EndpointOpenSilence::Millis(0);
        assert!(matches!(c.to_raw(init::session_config()), Err(Error::InvalidRequest { .. })));
    }

    #[test]
    fn commit_settings_to_c() {
        let mut c = SessionConfig::new("m");
        c.commit_pause = CommitPause::Off;
        c.commit_min_speech_ms = Some(800);
        c.partial_model_id = Some("draft".into());
        let r = c.to_raw(init::session_config()).unwrap();
        assert_eq!(r.raw.commit_pause_ms, sys::VOCARET_COMMIT_OFF);
        assert_eq!(r.raw.commit_min_speech_ms, 800);
        assert_eq!(s(r.raw.partial_model_id).as_deref(), Some("draft"));
        c.commit_pause = CommitPause::Millis(250);
        c.partial_model_id = Some(String::new());
        let r = c.to_raw(init::session_config()).unwrap();
        assert_eq!(r.raw.commit_pause_ms, 250);
        assert!(r.raw.partial_model_id.is_null());
        for bad in [0, u32::MAX] {
            c.commit_pause = CommitPause::Millis(bad);
            assert!(matches!(c.to_raw(init::session_config()), Err(Error::InvalidRequest { .. })));
        }
        c.commit_pause = CommitPause::Default;
        c.commit_min_speech_ms = Some(0);
        assert!(matches!(c.to_raw(init::session_config()), Err(Error::InvalidRequest { .. })));
        c.commit_min_speech_ms = None;
        assert_eq!(c.to_raw(init::session_config()).unwrap().raw.commit_min_speech_ms, 0);
    }

    /// Rust defaults must equal what the native `*_init` functions write,
    /// field by field (link-dependent). Converting onto a poisoned base
    /// proves `to_raw` writes every field, so this compares Rust values, not
    /// values inherited from the base.
    #[cfg(not(feature = "no-link"))]
    #[test]
    fn defaults_match_native_init() {
        let mut base: sys::vocaret_session_config = poisoned();
        base.context = poisoned();
        let r = SessionConfig::default().to_raw(base).unwrap().raw;
        let c = init::session_config();
        assert_eq!(session_fields(&r), session_fields(&c), "SessionConfig::default() vs vocaret_session_config_init");
        assert_eq!(c.struct_size as usize, core::mem::size_of::<sys::vocaret_session_config>());
        assert_eq!(c.context.struct_size as usize, core::mem::size_of::<sys::vocaret_context>());
        assert!(c.model_id.is_null());

        let r = EngineConfig::default().to_raw(poisoned()).unwrap().raw;
        let c = init::engine_config();
        assert_eq!(engine_fields(&r), engine_fields(&c), "EngineConfig::default() vs vocaret_engine_config_init");

        let mut base: sys::vocaret_model_config = poisoned();
        base.flags = 0;
        let r = ModelConfig::default().to_raw(base).unwrap().raw;
        let c = init::model_config();
        assert_eq!(r.flags, c.flags, "ModelConfig::default() vs vocaret_model_config_init");
        assert!(c.id.is_null() && c.path.is_null());

        let r = Context::default().to_raw(poisoned()).unwrap().raw;
        let c = init::context();
        assert_eq!(
            (r.vocabulary_count, r.vocabulary.is_null(), r.preceding_text.is_null(), r.vocabulary_boost.to_bits()),
            (c.vocabulary_count, c.vocabulary.is_null(), c.preceding_text.is_null(), c.vocabulary_boost.to_bits()),
            "Context::default() vs vocaret_context_init"
        );
    }
}
