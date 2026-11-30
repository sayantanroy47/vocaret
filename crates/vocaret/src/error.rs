//! Error type: one variant per `vocaret_status` code plus Rust-side problems.

use vocaret_sys as sys;

/// Result alias used throughout this crate.
pub type Result<T, E = Error> = core::result::Result<T, E>;

fn sfx(message: &str) -> String {
    if message.is_empty() {
        String::new()
    } else {
        format!(": {message}")
    }
}

/// Everything that can go wrong.
///
/// Variants that correspond to a native `vocaret_status` carry the detail
/// message the library reported for that failure, copied on the failing
/// thread right after the call (it is only valid until the next call there).
///
/// With the `serde` feature this serializes as
/// `{"kind": "overrun", "code": 23, "message": "..."}` so a host can forward it
/// to its UI unchanged.
#[derive(thiserror::Error, Debug, Clone, PartialEq)]
#[non_exhaustive]
pub enum Error {
    /// `VOCARET_ERR_INVALID_ARGUMENT`: NULL handle/pointer, bad struct size, bad UTF-8.
    #[error("invalid argument{}", sfx(.message))]
    InvalidArgument { message: String },
    /// `VOCARET_ERR_INVALID_CONFIG`: a config field is out of range.
    #[error("invalid config{}", sfx(.message))]
    InvalidConfig { message: String },
    /// `VOCARET_ERR_INVALID_STATE`: e.g. `push_audio` after `finish` without `reset`.
    #[error("invalid state{}", sfx(.message))]
    InvalidState { message: String },
    /// `VOCARET_ERR_UNSUPPORTED`: e.g. a language an English-only model can't do.
    #[error("unsupported{}", sfx(.message))]
    Unsupported { message: String },
    /// `VOCARET_ERR_MODEL_NOT_FOUND`: the model file does not exist or can't be opened.
    #[error("model not found{}", sfx(.message))]
    ModelNotFound { message: String },
    /// `VOCARET_ERR_MODEL_INVALID`: not a model this build can run, or corrupt.
    #[error("invalid model{}", sfx(.message))]
    ModelInvalid { message: String },
    /// `VOCARET_ERR_MODEL_NOT_LOADED`: no model with that id (or still loading).
    #[error("model not loaded{}", sfx(.message))]
    ModelNotLoaded { message: String },
    /// `VOCARET_ERR_MODEL_EXISTS`: the model id is already in use.
    #[error("model id already in use{}", sfx(.message))]
    ModelExists { message: String },
    /// `VOCARET_ERR_MODEL_IN_USE`: unload refused while sessions reference the model.
    #[error("model in use{}", sfx(.message))]
    ModelInUse { message: String },
    /// `VOCARET_ERR_OUT_OF_MEMORY`: an allocation failed.
    #[error("out of memory{}", sfx(.message))]
    OutOfMemory { message: String },
    /// `VOCARET_ERR_BUDGET_EXCEEDED`: would exceed `memory_budget_bytes`.
    #[error("memory budget exceeded{}", sfx(.message))]
    BudgetExceeded { message: String },
    /// `VOCARET_ERR_TOO_MANY_SESSIONS`: `max_sessions` are already open.
    #[error("too many sessions{}", sfx(.message))]
    TooManySessions { message: String },
    /// `VOCARET_ERR_OVERRUN`: `push_audio` found the buffer full and took
    /// nothing. Back off (drain events, wait a little) and push the same
    /// samples again.
    #[error("audio buffer overrun{}", sfx(.message))]
    Overrun { message: String },
    /// `VOCARET_ERR_CANCELLED`.
    #[error("cancelled{}", sfx(.message))]
    Cancelled { message: String },
    /// `VOCARET_ERR_SHUTDOWN`: the engine was destroyed.
    #[error("engine shut down{}", sfx(.message))]
    Shutdown { message: String },
    /// `VOCARET_ERR_BACKEND`: the inference backend reported a failure.
    #[error("backend failure{}", sfx(.message))]
    Backend { message: String },
    /// `VOCARET_ERR_INTERNAL`: a bug in the native core.
    #[error("internal error{}", sfx(.message))]
    Internal { message: String },
    /// A status code this version of the crate does not know.
    #[error("unknown status {code}{}", sfx(.message))]
    Unknown { code: i32, message: String },

    // ---- Rust-side problems (never produced by the native library) ----
    /// A string passed to the library contains an interior NUL byte.
    #[error("string for `{field}` contains a NUL byte")]
    InteriorNul { field: String },
    /// The session was closed with [`Session::close`](crate::Session::close)
    /// (or the native handle reported it closed while a call was waiting).
    #[error("session closed")]
    Closed,
    /// An API was called from inside a library callback (a log closure, or a
    /// waker that runs inline in the notify hook), which the C contract
    /// forbids. Nothing was done.
    #[error("re-entrant call{}", sfx(.message))]
    CallbackReentry { message: String },
    /// A request was malformed before reaching the library (e.g. both `f32`
    /// and `i16` samples, or a sample-rate mismatch).
    #[error("invalid request{}", sfx(.message))]
    InvalidRequest { message: String },
}

macro_rules! status_table {
    ($($konst:ident => $variant:ident, $kind:literal;)*) => {
        impl Error {
            /// Builds the error for a native status code. `VOCARET_OK` and
            /// unknown codes map to [`Error::Unknown`].
            pub fn from_status(code: i32, message: impl Into<String>) -> Error {
                let message = message.into();
                $(
                    if code == sys::$konst as i32 {
                        return Error::$variant { message };
                    }
                )*
                Error::Unknown { code, message }
            }

            /// The native status code, for errors that came from the library.
            pub fn code(&self) -> Option<i32> {
                match self {
                    $( Error::$variant { .. } => Some(sys::$konst as i32), )*
                    Error::Unknown { code, .. } => Some(*code),
                    Error::InteriorNul { .. }
                    | Error::InvalidRequest { .. }
                    | Error::Closed
                    | Error::CallbackReentry { .. } => None,
                }
            }

            /// Stable snake_case name of the variant (the serde `kind`).
            pub fn kind(&self) -> &'static str {
                match self {
                    $( Error::$variant { .. } => $kind, )*
                    Error::Unknown { .. } => "unknown",
                    Error::InteriorNul { .. } => "interior_nul",
                    Error::InvalidRequest { .. } => "invalid_request",
                    Error::Closed => "closed",
                    Error::CallbackReentry { .. } => "callback_reentry",
                }
            }

            /// The detail message (may be empty).
            pub fn message(&self) -> &str {
                match self {
                    $( Error::$variant { message } => message, )*
                    Error::Unknown { message, .. } => message,
                    Error::InteriorNul { field } => field,
                    Error::InvalidRequest { message } => message,
                    Error::Closed => "",
                    Error::CallbackReentry { message } => message,
                }
            }

            #[cfg(feature = "serde")]
            pub(crate) fn from_kind(kind: &str, code: Option<i32>, message: String) -> Error {
                match kind {
                    $( $kind => Error::$variant { message }, )*
                    "interior_nul" => Error::InteriorNul { field: message },
                    "invalid_request" => Error::InvalidRequest { message },
                    "closed" => Error::Closed,
                    "callback_reentry" => Error::CallbackReentry { message },
                    _ => Error::Unknown { code: code.unwrap_or(-1), message },
                }
            }
        }

        /// Every native status the crate maps, as `(code, kind)`.
        #[cfg(test)]
        pub(crate) const MAPPED_STATUSES: &[(&str, i32, &str)] = &[
            $( (stringify!($konst), sys::$konst as i32, $kind), )*
        ];
    };
}

status_table! {
    VOCARET_ERR_INVALID_ARGUMENT => InvalidArgument, "invalid_argument";
    VOCARET_ERR_INVALID_CONFIG => InvalidConfig, "invalid_config";
    VOCARET_ERR_INVALID_STATE => InvalidState, "invalid_state";
    VOCARET_ERR_UNSUPPORTED => Unsupported, "unsupported";
    VOCARET_ERR_MODEL_NOT_FOUND => ModelNotFound, "model_not_found";
    VOCARET_ERR_MODEL_INVALID => ModelInvalid, "model_invalid";
    VOCARET_ERR_MODEL_NOT_LOADED => ModelNotLoaded, "model_not_loaded";
    VOCARET_ERR_MODEL_EXISTS => ModelExists, "model_exists";
    VOCARET_ERR_MODEL_IN_USE => ModelInUse, "model_in_use";
    VOCARET_ERR_OUT_OF_MEMORY => OutOfMemory, "out_of_memory";
    VOCARET_ERR_BUDGET_EXCEEDED => BudgetExceeded, "budget_exceeded";
    VOCARET_ERR_TOO_MANY_SESSIONS => TooManySessions, "too_many_sessions";
    VOCARET_ERR_OVERRUN => Overrun, "overrun";
    VOCARET_ERR_CANCELLED => Cancelled, "cancelled";
    VOCARET_ERR_SHUTDOWN => Shutdown, "shutdown";
    VOCARET_ERR_BACKEND => Backend, "backend";
    VOCARET_ERR_INTERNAL => Internal, "internal";
}

impl Error {
    /// True for [`Error::Overrun`]: retry the same push after backing off.
    pub fn is_overrun(&self) -> bool {
        matches!(self, Error::Overrun { .. })
    }

    /// True for [`Error::Shutdown`]: the engine is gone; the session is dead.
    pub fn is_shutdown(&self) -> bool {
        matches!(self, Error::Shutdown { .. })
    }

    pub(crate) fn shutdown_rust() -> Error {
        Error::Shutdown { message: "the engine was shut down".into() }
    }
}

/// Converts a status returned by the call that *just* returned on this thread
/// into a `Result`, copying `vocaret_last_error_message()` immediately.
///
/// Must be called before any other vocaret call on this thread, since the
/// message is only valid until then.
#[inline]
pub(crate) fn check(status: sys::vocaret_status) -> Result<()> {
    if status == sys::VOCARET_OK {
        return Ok(());
    }
    // SAFETY: vocaret_last_error_message takes no arguments and returns a
    // NUL-terminated string (possibly "") valid until the next vocaret call
    // on this thread; we copy it right away.
    let message = unsafe { crate::ffi::cstr_lossy(sys::vocaret_last_error_message()) };
    Err(Error::from_status(status as i32, message))
}

#[cfg(feature = "serde")]
mod serde_impl {
    use super::Error;
    use serde::{Deserialize, Deserializer, Serialize, Serializer};

    #[derive(Serialize, Deserialize)]
    struct Repr {
        kind: String,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        code: Option<i32>,
        #[serde(default)]
        message: String,
    }

    impl Serialize for Error {
        fn serialize<S: Serializer>(&self, s: S) -> Result<S::Ok, S::Error> {
            Repr { kind: self.kind().to_owned(), code: self.code(), message: self.message().to_owned() }.serialize(s)
        }
    }

    impl<'de> Deserialize<'de> for Error {
        fn deserialize<D: Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
            let r = Repr::deserialize(d)?;
            Ok(Error::from_kind(&r.kind, r.code, r.message))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Every `VOCARET_ERR_*` constant in the checked-in bindings, parsed from
    /// the bindings source so that a newly added constant fails this test
    /// until it gets its own variant.
    fn status_constants_in_bindings() -> Vec<(String, i32)> {
        sys::BINDINGS_SOURCE
            .lines()
            .filter_map(|l| l.trim().strip_prefix("pub const "))
            .filter_map(|l| {
                let (name, rest) = l.split_once(':')?;
                let (ty, value) = rest.split_once('=')?;
                if ty.trim() != "vocaret_status" || !name.starts_with("VOCARET_ERR_") {
                    return None;
                }
                let value = value.trim().trim_end_matches(';').trim().parse().ok()?;
                Some((name.trim().to_owned(), value))
            })
            .collect()
    }

    #[test]
    fn every_status_constant_is_mapped() {
        let consts = status_constants_in_bindings();
        assert_eq!(consts.len(), 17, "expected 17 VOCARET_ERR_* constants, found {consts:?}");
        for (name, code) in &consts {
            let mapped = MAPPED_STATUSES.iter().find(|(n, _, _)| n == name);
            assert!(mapped.is_some(), "{name} = {code} has no Error variant");
            let e = Error::from_status(*code, "m");
            assert!(!matches!(e, Error::Unknown { .. }), "{name} maps to Unknown");
            assert_eq!(e.code(), Some(*code), "{name}");
            assert_eq!(e.message(), "m");
            assert_eq!(Some(e.kind()), mapped.map(|m| m.2));
        }
        assert_eq!(MAPPED_STATUSES.len(), consts.len(), "a mapped status no longer exists");
    }

    #[test]
    fn unknown_and_ok_codes() {
        assert_eq!(Error::from_status(999, "x"), Error::Unknown { code: 999, message: "x".into() });
        assert!(matches!(Error::from_status(0, ""), Error::Unknown { code: 0, .. }));
        assert!(Error::from_status(23, "").is_overrun());
        assert!(Error::from_status(31, "").is_shutdown());
    }

    #[test]
    fn display() {
        assert_eq!(Error::from_status(23, "").to_string(), "audio buffer overrun");
        assert_eq!(Error::from_status(10, "no file x.bin").to_string(), "model not found: no file x.bin");
        assert_eq!(
            Error::InteriorNul { field: "model_id".into() }.to_string(),
            "string for `model_id` contains a NUL byte"
        );
    }

    #[cfg(feature = "serde")]
    #[test]
    fn serde_round_trip_every_variant() {
        let mut all: Vec<Error> = MAPPED_STATUSES.iter().map(|(_, c, _)| Error::from_status(*c, "detail")).collect();
        all.push(Error::Unknown { code: 77, message: "?".into() });
        all.push(Error::InteriorNul { field: "languages".into() });
        all.push(Error::InvalidRequest { message: "both".into() });
        all.push(Error::Closed);
        all.push(Error::CallbackReentry { message: "from log".into() });
        for e in all {
            let json = serde_json::to_string(&e).unwrap();
            let back: Error = serde_json::from_str(&json).unwrap();
            assert_eq!(back, e, "{json}");
        }
        let json = serde_json::to_value(Error::from_status(23, "full")).unwrap();
        assert_eq!(json, serde_json::json!({"kind": "overrun", "code": 23, "message": "full"}));
        let e: Error = serde_json::from_str(r#"{"kind":"brand_new","code":55}"#).unwrap();
        assert_eq!(e, Error::Unknown { code: 55, message: String::new() });
    }
}
