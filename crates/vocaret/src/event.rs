//! Events, live level, stats, model info and one-shot request/response types.

use crate::config::Context;
use crate::error::Error;
use crate::ffi::{chars_lossy, cstr_lossy};
use vocaret_sys as sys;

#[cfg(feature = "serde")]
use serde::{Deserialize, Serialize};

/// Number of spectrum bands in [`Level::bands`].
pub const LEVEL_BANDS: usize = 8;
const _: () = assert!(LEVEL_BANDS == sys::VOCARET_LEVEL_BANDS as usize);

/// Ordering information carried by every event.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct EventMeta {
    /// Strictly increasing per session.
    pub sequence: u64,
    /// Increments on [`Session::reset`](crate::Session::reset).
    pub generation: u32,
    /// Increments per utterance within a generation.
    pub utterance_id: u32,
}

/// Hypothesis for the utterance in progress.
///
/// `text` replaces the previous partial of the same `utterance_id`. Its first
/// `stable_bytes` bytes are settled and will not change in later partials.
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct Partial {
    pub meta: EventMeta,
    pub text: String,
    /// Settled prefix length in bytes, as reported by the library. Use
    /// [`stable`](Self::stable) / [`unstable`](Self::unstable) to split safely.
    pub stable_bytes: usize,
    /// ISO-639-1 code for this utterance, "" if not known yet.
    pub language: String,
    pub language_confidence: f32,
    pub audio_start_ms: u32,
    pub audio_end_ms: u32,
    pub decode_ms: u32,
    /// The decoder's text before cleanup (equal to `text` when cleanup is off
    /// or changed nothing).
    pub verbatim_text: String,
    /// The running transcript of the take (every non-empty final of this
    /// generation, joined, then this live partial). Render this and do no
    /// string surgery: see [`transcript_stable`](Self::transcript_stable).
    pub transcript: String,
    /// Bytes of `transcript` that will not change any more.
    pub transcript_stable_bytes: usize,
}

/// `bytes` clamped to `text` and rounded *down* to a UTF-8 character
/// boundary, so a character only counts once all of its bytes do.
pub(crate) fn floor_boundary(text: &str, bytes: usize) -> usize {
    let mut i = bytes.min(text.len());
    while i > 0 && !text.is_char_boundary(i) {
        i -= 1;
    }
    i
}

/// Splits `text` at `bytes` (see [`floor_boundary`]). Never panics.
pub(crate) fn split_at_floor(text: &str, bytes: usize) -> (&str, &str) {
    let i = floor_boundary(text, bytes);
    (text.get(..i).unwrap_or(""), text.get(i..).unwrap_or(""))
}

impl Partial {
    /// `stable_bytes`, clamped to the text length and rounded *down* to a
    /// UTF-8 character boundary, so a character is only reported stable once
    /// all of its bytes are.
    pub fn stable_len(&self) -> usize {
        floor_boundary(&self.text, self.stable_bytes)
    }

    /// The settled prefix. Never panics, whatever `stable_bytes` says.
    pub fn stable(&self) -> &str {
        split_at_floor(&self.text, self.stable_bytes).0
    }

    /// The part that may still change. `stable() + unstable() == text`.
    pub fn unstable(&self) -> &str {
        split_at_floor(&self.text, self.stable_bytes).1
    }

    /// The settled part of the running transcript: the finished utterances.
    /// The utterance in progress is live until its final arrives (the final
    /// may still rewrite it); [`stable`](Self::stable) is the optional middle
    /// tier (what later partials won't change). Splits safely, like `stable`.
    pub fn transcript_stable(&self) -> &str {
        split_at_floor(&self.transcript, self.transcript_stable_bytes).0
    }

    /// The live tail of the running transcript.
    /// `transcript_stable() + transcript_unstable() == transcript`.
    pub fn transcript_unstable(&self) -> &str {
        split_at_floor(&self.transcript, self.transcript_stable_bytes).1
    }
}

/// How a final's text attaches to the previous non-empty final of the same
/// generation (`VOCARET_JOIN_*`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum Join {
    /// The first final with text in this generation.
    #[default]
    First,
    /// Starts a new sentence after the previous final.
    Sentence,
    /// Continues the previous final's sentence: its closing `.`/`?`/`!` was a
    /// pause, not a sentence end (the running transcript has the corrected
    /// punctuation).
    Continue,
    /// A final without text (rejected utterance): nothing joins and the
    /// running transcript is unchanged.
    None,
    /// The user corrected the previous final in a new utterance ("...to
    /// Redis." (pause) "No wait, Postgres."): this final's text is the
    /// corrected whole and replaces the previous final's text. Its words cover
    /// both utterances. Needs [`CleanupFlags::self_correction`](crate::CleanupFlags).
    Replace,
    /// A value this version of the crate does not know.
    Unknown(u32),
}

impl Join {
    pub(crate) fn from_c(v: u32) -> Join {
        match v {
            sys::VOCARET_JOIN_FIRST => Join::First,
            sys::VOCARET_JOIN_SENTENCE => Join::Sentence,
            sys::VOCARET_JOIN_CONTINUE => Join::Continue,
            sys::VOCARET_JOIN_NONE => Join::None,
            sys::VOCARET_JOIN_REPLACE => Join::Replace,
            other => Join::Unknown(other),
        }
    }
}

/// One recognised word (`vocaret_word`).
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct Word {
    pub text: String,
    /// Relative to the session's audio clock.
    pub start_ms: u32,
    pub end_ms: u32,
    /// 0..1.
    pub confidence: f32,
    /// Matched a context vocabulary term.
    pub vocabulary: bool,
    /// Low confidence, or undecodable bytes were dropped from its text.
    pub uncertain: bool,
    /// Removed by the cleanup stage: not in the final's `text` (a UI may offer
    /// to restore it).
    pub removed: bool,
    /// What was heard here before a stage rewrote the word: a vocabulary
    /// correction ("readies" for `Redis`), spoken symbols ("source slash app"
    /// for `source/app`) or a self-correction (the words it replaced). A UI
    /// can offer it as a one-click alternative.
    pub original: Option<String>,
}

/// What a voice command asks the host to do (`VOCARET_COMMAND_*`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum CommandKind {
    /// "New line."
    NewLine,
    /// "New paragraph."
    NewParagraph,
    /// "Scratch that." as a whole utterance: undo the previous dictation.
    Undo,
    /// "Replace `target` with `replacement`." / "Change X to Y." A target that
    /// starts with an article or a pronoun ("Change the timeout to ...") is
    /// an instruction, dictated rather than reported.
    Replace,
    /// "Delete `target`." / "Delete the word X."
    Delete,
    /// "Delete the last word."
    DeleteLastWord,
    /// "Delete the last sentence."
    DeleteLastSentence,
    /// "Make that a list."
    BulletList,
    /// "Make that a numbered list."
    NumberedList,
    /// "Send it."
    Send,
    /// "Clear everything."
    Clear,
    /// A value this version of the crate does not know.
    Unknown(u32),
}

/// `Unknown(0)`, which is no command (`VOCARET_COMMAND_NONE`): a defaulted
/// [`Command`] must not read as an instruction to edit the draft.
impl Default for CommandKind {
    fn default() -> Self {
        CommandKind::Unknown(0)
    }
}

impl CommandKind {
    pub(crate) fn from_c(v: u32) -> Option<CommandKind> {
        Some(match v {
            sys::VOCARET_COMMAND_NONE => return None,
            sys::VOCARET_COMMAND_NEW_LINE => CommandKind::NewLine,
            sys::VOCARET_COMMAND_NEW_PARAGRAPH => CommandKind::NewParagraph,
            sys::VOCARET_COMMAND_UNDO => CommandKind::Undo,
            sys::VOCARET_COMMAND_REPLACE => CommandKind::Replace,
            sys::VOCARET_COMMAND_DELETE => CommandKind::Delete,
            sys::VOCARET_COMMAND_DELETE_LAST_WORD => CommandKind::DeleteLastWord,
            sys::VOCARET_COMMAND_DELETE_LAST_SENTENCE => CommandKind::DeleteLastSentence,
            sys::VOCARET_COMMAND_BULLET_LIST => CommandKind::BulletList,
            sys::VOCARET_COMMAND_NUMBERED_LIST => CommandKind::NumberedList,
            sys::VOCARET_COMMAND_SEND => CommandKind::Send,
            sys::VOCARET_COMMAND_CLEAR => CommandKind::Clear,
            other => CommandKind::Unknown(other),
        })
    }
}

/// A voice command spoken as the last sentence of a final. Its words are not
/// in the final's `text`; the host inserts `text` first, then applies this to
/// its draft (the engine does not know the draft).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct Command {
    pub kind: CommandKind,
    /// `Replace` / `Delete`: the words to find in the draft, as spoken ("use
    /// state" for `useState`: match loosely).
    pub target: String,
    /// `Replace`: the new words.
    pub replacement: String,
    /// The sentence as spoken. Dictate this instead when a `Replace` or
    /// `Delete` target is not in the draft.
    pub said: String,
}

/// A finished utterance. `text` is authoritative; empty text means the
/// utterance was rejected (noise, hallucination guard).
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct Transcript {
    pub meta: EventMeta,
    pub text: String,
    /// Filled when [`SessionConfig::word_details`](crate::SessionConfig::word_details) is on.
    pub words: Vec<Word>,
    pub language: String,
    pub language_confidence: f32,
    /// Mean word confidence, 0..1.
    pub confidence: f32,
    pub audio_start_ms: u32,
    pub audio_end_ms: u32,
    /// Backend wall time for this result.
    pub decode_ms: u32,
    /// Endpoint detected -> event queued.
    pub latency_ms: u32,
    /// The decoder's text before cleanup (equal to `text` when cleanup is off
    /// or changed nothing).
    pub verbatim_text: String,
    /// How `text` attaches to the previous non-empty final of this generation.
    pub join: Join,
    /// The running transcript of the take after this final: every non-empty
    /// final of this generation, joined, with corrected punctuation where a
    /// later final continued a sentence.
    pub transcript: String,
    /// Bytes of `transcript` that will not change any more.
    pub transcript_stable_bytes: usize,
    /// A voice command spoken as the last sentence (cleanup rule `commands`).
    pub command: Option<Command>,
}

impl Transcript {
    /// The settled part of the running transcript (never panics).
    pub fn transcript_stable(&self) -> &str {
        split_at_floor(&self.transcript, self.transcript_stable_bytes).0
    }

    /// The part of the running transcript that may still change.
    pub fn transcript_unstable(&self) -> &str {
        split_at_floor(&self.transcript, self.transcript_stable_bytes).1
    }
}

/// An error reported through the event queue. The session stays usable
/// unless the error is [`Error::Shutdown`].
#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize))]
#[non_exhaustive]
pub struct ErrorEvent {
    pub meta: EventMeta,
    pub error: Error,
}

/// Something that happened in a session.
///
/// With `serde` this is internally tagged: `{"type": "final", "meta": {..}, "text": ..}`.
#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(tag = "type", rename_all = "snake_case"))]
#[non_exhaustive]
pub enum Event {
    /// An utterance began.
    SpeechStart { meta: EventMeta, audio_start_ms: u32 },
    /// Hypothesis for the utterance in progress.
    Partial(Partial),
    /// Endpoint detected; the final is being decoded.
    SpeechEnd { meta: EventMeta, audio_start_ms: u32, audio_end_ms: u32 },
    /// The utterance is done.
    Final(Transcript),
    /// `finish()` fully drained.
    Finished { meta: EventMeta },
    /// Answers one `flush()`: the final of every utterance in the audio
    /// pushed before that call came before this event.
    Flushed { meta: EventMeta },
    /// `cancel()` took effect.
    Cancelled { meta: EventMeta },
    /// Audio was dropped (`OverrunPolicy::DropOldest`).
    Overrun { meta: EventMeta, dropped_ms: u32 },
    /// An error; see [`ErrorEvent`].
    Error(ErrorEvent),
    /// An event kind this version of the crate does not know.
    Unknown { meta: EventMeta, kind: i32 },
}

impl Event {
    pub fn meta(&self) -> EventMeta {
        match self {
            Event::SpeechStart { meta, .. }
            | Event::SpeechEnd { meta, .. }
            | Event::Finished { meta }
            | Event::Flushed { meta }
            | Event::Cancelled { meta }
            | Event::Overrun { meta, .. }
            | Event::Unknown { meta, .. } => *meta,
            Event::Partial(p) => p.meta,
            Event::Final(t) => t.meta,
            Event::Error(e) => e.meta,
        }
    }

    /// The event a stream/iterator yields once when polling itself fails
    /// (typically [`Error::Shutdown`]) before it ends.
    pub(crate) fn from_poll_error(error: Error) -> Event {
        Event::Error(ErrorEvent { meta: EventMeta::default(), error })
    }

    /// Converts a library event.
    ///
    /// # Safety
    /// `ev` must be an event returned by `vocaret_session_poll` that has not
    /// been freed yet (its strings and word array are valid until then).
    pub(crate) unsafe fn from_raw(ev: &sys::vocaret_event) -> Event {
        let meta = EventMeta { sequence: ev.sequence, generation: ev.generation, utterance_id: ev.utterance_id };
        let text = || {
            // SAFETY: strings inside a live event are NULL or NUL-terminated
            // and valid until vocaret_event_free.
            unsafe { cstr_lossy(ev.text) }
        };
        let language = chars_lossy(&ev.language);
        // Fields appended after the first layout: only read when the library's
        // struct_size says they exist.
        let has_appended = ev.struct_size as usize
            >= core::mem::offset_of!(sys::vocaret_event, transcript)
                + core::mem::size_of::<*const core::ffi::c_char>();
        let appended = || -> (String, u32, String, usize) {
            if !has_appended {
                return (text(), 0, String::new(), 0);
            }
            // SAFETY: as for `text`; these strings are never NULL per the
            // header, and cstr_lossy tolerates NULL anyway.
            let (verbatim, transcript) = unsafe { (cstr_lossy(ev.verbatim_text), cstr_lossy(ev.transcript)) };
            (verbatim, ev.join, transcript, ev.transcript_stable_bytes as usize)
        };
        match ev.kind {
            k if k == sys::VOCARET_EVENT_SPEECH_START as i32 => {
                Event::SpeechStart { meta, audio_start_ms: ev.audio_start_ms }
            }
            k if k == sys::VOCARET_EVENT_PARTIAL as i32 => {
                let (verbatim_text, _, transcript, transcript_stable_bytes) = appended();
                Event::Partial(Partial {
                    meta,
                    text: text(),
                    stable_bytes: ev.stable_bytes as usize,
                    language,
                    language_confidence: ev.language_confidence,
                    audio_start_ms: ev.audio_start_ms,
                    audio_end_ms: ev.audio_end_ms,
                    decode_ms: ev.decode_ms,
                    verbatim_text,
                    transcript,
                    transcript_stable_bytes,
                })
            }
            k if k == sys::VOCARET_EVENT_SPEECH_END as i32 => {
                Event::SpeechEnd { meta, audio_start_ms: ev.audio_start_ms, audio_end_ms: ev.audio_end_ms }
            }
            k if k == sys::VOCARET_EVENT_FINAL as i32 => {
                // The command fields and the word originals.
                let has_command_fields = ev.struct_size as usize
                    >= core::mem::offset_of!(sys::vocaret_event, word_originals)
                        + core::mem::size_of::<*const *const core::ffi::c_char>();
                let originals = if has_command_fields { ev.word_originals } else { core::ptr::null() };
                // SAFETY: forwarded from this function's contract.
                let words = unsafe { words_from_raw(ev.words, ev.word_count, originals) };
                let (verbatim_text, join, transcript, transcript_stable_bytes) = appended();
                let command = if has_command_fields {
                    CommandKind::from_c(ev.command).map(|kind| Command {
                        kind,
                        // SAFETY: as for `text`.
                        target: unsafe { cstr_lossy(ev.command_target) },
                        // SAFETY: as for `text`.
                        replacement: unsafe { cstr_lossy(ev.command_replacement) },
                        // SAFETY: as for `text`.
                        said: unsafe { cstr_lossy(ev.command_said) },
                    })
                } else {
                    None
                };
                Event::Final(Transcript {
                    meta,
                    text: text(),
                    words,
                    language,
                    language_confidence: ev.language_confidence,
                    confidence: ev.confidence,
                    audio_start_ms: ev.audio_start_ms,
                    audio_end_ms: ev.audio_end_ms,
                    decode_ms: ev.decode_ms,
                    latency_ms: ev.latency_ms,
                    verbatim_text,
                    join: Join::from_c(join),
                    transcript,
                    transcript_stable_bytes,
                    command,
                })
            }
            k if k == sys::VOCARET_EVENT_FINISHED as i32 => Event::Finished { meta },
            k if k == sys::VOCARET_EVENT_FLUSHED as i32 => Event::Flushed { meta },
            k if k == sys::VOCARET_EVENT_CANCELLED as i32 => Event::Cancelled { meta },
            k if k == sys::VOCARET_EVENT_OVERRUN as i32 => Event::Overrun { meta, dropped_ms: ev.dropped_ms },
            k if k == sys::VOCARET_EVENT_ERROR as i32 => {
                // SAFETY: see above.
                let message = unsafe { cstr_lossy(ev.message) };
                Event::Error(ErrorEvent { meta, error: Error::from_status(ev.status, message) })
            }
            kind => Event::Unknown { meta, kind },
        }
    }
}

/// # Safety
/// `words` must be NULL or point to `count` valid `vocaret_word`s whose
/// strings are valid for the duration of the call; `originals` NULL or
/// `count` entries, each NULL or a valid string.
unsafe fn words_from_raw(
    words: *const sys::vocaret_word,
    count: u32,
    originals: *const *const core::ffi::c_char,
) -> Vec<Word> {
    if words.is_null() || count == 0 {
        return Vec::new();
    }
    // SAFETY: non-NULL and `count` elements long per this function's contract.
    let slice = unsafe { core::slice::from_raw_parts(words, count as usize) };
    let origs: &[*const core::ffi::c_char] = if originals.is_null() {
        &[]
    } else {
        // SAFETY: `count` entries per this function's contract.
        unsafe { core::slice::from_raw_parts(originals, count as usize) }
    };
    slice
        .iter()
        .enumerate()
        .map(|(i, w)| Word {
            // SAFETY: word strings live as long as the event.
            text: unsafe { cstr_lossy(w.text) },
            start_ms: w.start_ms,
            end_ms: w.end_ms,
            confidence: w.confidence,
            vocabulary: w.flags & sys::VOCARET_WORD_FLAG_VOCABULARY != 0,
            uncertain: w.flags & sys::VOCARET_WORD_FLAG_UNCERTAIN != 0,
            removed: w.flags & sys::VOCARET_WORD_FLAG_REMOVED != 0,
            original: origs
                .get(i)
                .filter(|p| !p.is_null())
                // SAFETY: a non-NULL original is a valid string of the event.
                .map(|p| unsafe { cstr_lossy(*p) }),
        })
        .collect()
}

/// Session state as seen by the level meter (`vocaret_session_state`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(rename_all = "snake_case"))]
#[non_exhaustive]
pub enum SessionState {
    /// Open, no speech right now.
    #[default]
    Listening,
    /// Inside an utterance.
    Speech,
    /// Endpoint reached or `finish()` called; decoding the tail.
    Finalizing,
    Finished,
    Cancelled,
    /// A state this version of the crate does not know.
    #[cfg_attr(feature = "serde", serde(other))]
    Unknown,
}

impl SessionState {
    pub(crate) fn from_c(v: i32) -> SessionState {
        match v {
            x if x == sys::VOCARET_STATE_LISTENING as i32 => SessionState::Listening,
            x if x == sys::VOCARET_STATE_SPEECH as i32 => SessionState::Speech,
            x if x == sys::VOCARET_STATE_FINALIZING as i32 => SessionState::Finalizing,
            x if x == sys::VOCARET_STATE_FINISHED as i32 => SessionState::Finished,
            x if x == sys::VOCARET_STATE_CANCELLED as i32 => SessionState::Cancelled,
            _ => SessionState::Unknown,
        }
    }
}

/// Live input level for a microphone UI (`vocaret_level`). Wait-free to
/// read; meant to be sampled once per animation frame.
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct Level {
    pub state: SessionState,
    /// 0..1, dB-mapped and smoothed, ready to drive UI.
    pub rms: f32,
    /// 0..1, fast attack / slow release.
    pub peak: f32,
    /// 0..1.
    pub speech_prob: f32,
    /// 0..1 each, log-spaced ~80 Hz..7.6 kHz.
    pub bands: [f32; LEVEL_BANDS],
    /// Total audio pushed in this generation.
    pub audio_ms: u64,
}

impl Level {
    pub(crate) fn from_raw(l: &sys::vocaret_level) -> Level {
        Level {
            state: SessionState::from_c(l.state),
            rms: l.rms,
            peak: l.peak,
            speech_prob: l.speech_prob,
            bands: l.bands,
            audio_ms: l.audio_ms,
        }
    }
}

/// Engine counters (`vocaret_engine_stats`).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct EngineStats {
    pub sessions_open: u32,
    pub models_loaded: u32,
    /// Sessions waiting for a decode worker now.
    pub decodes_queued: u32,
    /// Accounted memory in use.
    pub memory_bytes: u64,
    /// 0 = unlimited.
    pub memory_budget_bytes: u64,
    pub decodes_total: u64,
    /// Coalesced because newer audio superseded them.
    pub partial_decodes_skipped: u64,
    /// Audio decoded into finals.
    pub audio_ms_total: u64,
    /// Wall time spent in the backend.
    pub decode_ms_total: u64,
}

impl EngineStats {
    pub(crate) fn from_raw(s: &sys::vocaret_engine_stats) -> EngineStats {
        EngineStats {
            sessions_open: s.sessions_open,
            models_loaded: s.models_loaded,
            decodes_queued: s.decodes_queued,
            memory_bytes: s.memory_bytes,
            memory_budget_bytes: s.memory_budget_bytes,
            decodes_total: s.decodes_total,
            partial_decodes_skipped: s.partial_decodes_skipped,
            audio_ms_total: s.audio_ms_total,
            decode_ms_total: s.decode_ms_total,
        }
    }
}

/// Facts about a loaded model (`vocaret_model_info`).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct ModelInfo {
    pub id: String,
    /// E.g. "large-v3-turbo".
    #[cfg_attr(feature = "serde", serde(rename = "type"))]
    pub model_type: String,
    /// `false` = English-only.
    pub multilingual: bool,
    pub file_bytes: u64,
    /// Accounted: weights + pooled decode states.
    pub memory_bytes: u64,
    pub audio_layers: u32,
    pub text_layers: u32,
    pub vocab_size: u32,
    pub load_ms: u32,
    /// Backend that runs the model: "whisper", "parakeet" or "fake". Empty
    /// when the native library predates the field.
    pub family: String,
    /// What the backend can do with a session's language and vocabulary settings.
    pub capabilities: ModelCapabilities,
}

/// What a model's backend can do (`VOCARET_MODEL_CAP_*`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct ModelCapabilities {
    /// Decoding follows the session's language choice. `false` (Parakeet):
    /// the model transcribes whatever is spoken and `languages` only
    /// restricts the language reported in events.
    pub language_select: bool,
    /// The language is identified from the audio. `false`: it is estimated
    /// from the decoded text.
    pub language_detect: bool,
    /// `preceding_text` and the vocabulary are used as a decoder prompt.
    pub prompt: bool,
    /// The vocabulary biases the decoder (`vocabulary_boost` applies).
    pub vocabulary_bias: bool,
}

impl ModelCapabilities {
    pub(crate) fn from_bits(bits: u32) -> ModelCapabilities {
        ModelCapabilities {
            language_select: bits & sys::VOCARET_MODEL_CAP_LANGUAGE_SELECT != 0,
            language_detect: bits & sys::VOCARET_MODEL_CAP_LANGUAGE_DETECT != 0,
            prompt: bits & sys::VOCARET_MODEL_CAP_PROMPT != 0,
            vocabulary_bias: bits & sys::VOCARET_MODEL_CAP_VOCAB_BIAS != 0,
        }
    }
}

impl ModelInfo {
    pub(crate) fn from_raw(m: &sys::vocaret_model_info) -> ModelInfo {
        ModelInfo {
            id: chars_lossy(&m.id),
            model_type: chars_lossy(&m.type_),
            multilingual: m.multilingual != 0,
            file_bytes: m.file_bytes,
            memory_bytes: m.memory_bytes,
            audio_layers: m.audio_layers,
            text_layers: m.text_layers,
            vocab_size: m.vocab_size,
            load_ms: m.load_ms,
            family: chars_lossy(&m.family),
            capabilities: ModelCapabilities::from_bits(m.capabilities),
        }
    }
}

/// One-shot transcription input for [`Session::transcribe`](crate::Session::transcribe).
///
/// Set exactly one of `samples` (f32 in [-1, 1]) or `samples_i16`.
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default, deny_unknown_fields))]
#[non_exhaustive]
pub struct TranscribeRequest {
    pub samples: Vec<f32>,
    pub samples_i16: Vec<i16>,
    /// Must equal the session's input sample rate; 0 = "whatever the session uses".
    pub sample_rate: u32,
    /// Replaces the session's context before the audio is pushed.
    pub context: Option<Context>,
}

impl TranscribeRequest {
    pub fn from_f32(samples: Vec<f32>, sample_rate: u32) -> TranscribeRequest {
        TranscribeRequest { samples, sample_rate, ..TranscribeRequest::default() }
    }

    pub fn from_i16(samples: Vec<i16>, sample_rate: u32) -> TranscribeRequest {
        TranscribeRequest { samples_i16: samples, sample_rate, ..TranscribeRequest::default() }
    }

    pub fn with_context(mut self, context: Context) -> Self {
        self.context = Some(context);
        self
    }

    pub(crate) fn sample_count(&self) -> usize {
        self.samples.len().max(self.samples_i16.len())
    }
}

/// One-shot transcription result.
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(Serialize, Deserialize), serde(default))]
#[non_exhaustive]
pub struct TranscribeResponse {
    /// The running transcript after the last final: the whole take as one
    /// clean string, joined the way the library joins finals (sentence
    /// continuations repaired). This is what to insert into a composer.
    pub transcript: String,
    /// Non-empty utterance texts joined with a single space (no join repair).
    pub text: String,
    /// Every non-rejected final, in order.
    pub utterances: Vec<Transcript>,
    /// ERROR events reported while transcribing (e.g. one failed decode).
    /// The session stays usable after them, so the other utterances are
    /// still in `utterances`; only SHUTDOWN (or the call failing) makes
    /// `transcribe` return `Err`.
    ///
    /// Not a count of failed utterances: ERROR events that have not been
    /// collected yet coalesce in the library's queue and the latest is kept,
    /// so several failures in quick succession can arrive as one. Empty
    /// means nothing failed.
    pub errors: Vec<ErrorEvent>,
    /// Audio dropped under [`OverrunPolicy::DropOldest`](crate::OverrunPolicy::DropOldest),
    /// summed over the OVERRUN events (0 with the default `Reject` policy,
    /// where the push is retried instead).
    pub dropped_ms: u64,
    /// Duration of the audio in the request.
    pub audio_ms: u64,
    /// Wall time from the first push to `Finished`.
    pub wall_ms: u64,
}

#[cfg(test)]
mod tests {
    use super::*;

    fn partial(text: &str, stable: usize) -> Partial {
        Partial { text: text.into(), stable_bytes: stable, ..Partial::default() }
    }

    #[test]
    fn stable_split_ascii() {
        let p = partial("hello world", 5);
        assert_eq!((p.stable(), p.unstable()), ("hello", " world"));
        let p = partial("hello", 99);
        assert_eq!((p.stable(), p.unstable()), ("hello", ""));
        let p = partial("", 3);
        assert_eq!((p.stable(), p.unstable()), ("", ""));
    }

    #[test]
    fn stable_split_never_cuts_a_code_point() {
        // "née 日本 🎉": é is 2 bytes, 日/本 are 3, 🎉 is 4.
        let text = "née 日本 🎉";
        for offset in 0..=text.len() + 4 {
            let p = partial(text, offset);
            let (s, u) = (p.stable(), p.unstable());
            assert_eq!(format!("{s}{u}"), text, "offset {offset}");
            assert!(s.len() <= offset);
            assert!(text.is_char_boundary(s.len()));
        }
        // Inside é (bytes 1..3): rounds down to 1.
        assert_eq!(partial(text, 2).stable(), "n");
        // Inside 日 (bytes 5..8).
        assert_eq!(partial(text, 6).stable(), "née ");
        assert_eq!(partial(text, 7).stable(), "née ");
        assert_eq!(partial(text, 8).stable(), "née 日");
        // Inside 🎉.
        let emoji_start = text.len() - 4;
        assert_eq!(partial(text, emoji_start + 3).unstable(), "🎉");
    }

    #[test]
    fn session_state_unknown() {
        assert_eq!(SessionState::from_c(2), SessionState::Finalizing);
        assert_eq!(SessionState::from_c(42), SessionState::Unknown);
    }

    #[test]
    fn event_meta_accessor() {
        let m = EventMeta { sequence: 7, generation: 1, utterance_id: 2 };
        assert_eq!(Event::Finished { meta: m }.meta(), m);
        assert_eq!(Event::Partial(Partial { meta: m, ..Partial::default() }).meta(), m);
        assert_eq!(Event::from_poll_error(Error::shutdown_rust()).meta(), EventMeta::default());
    }

    fn raw_event(kind: i32) -> sys::vocaret_event {
        // SAFETY: an all-zero vocaret_event is valid (NULL pointers, zero ints).
        let mut e: sys::vocaret_event = unsafe { core::mem::zeroed() };
        e.struct_size = core::mem::size_of::<sys::vocaret_event>() as u32;
        e.kind = kind;
        e.sequence = 3;
        e.generation = 1;
        e.utterance_id = 4;
        e
    }

    #[test]
    fn from_raw_final_with_words_and_null_strings() {
        let text = std::ffi::CString::new("hi there").unwrap();
        let w1 = std::ffi::CString::new("hi").unwrap();
        let words = [
            sys::vocaret_word { text: w1.as_ptr(), start_ms: 0, end_ms: 200, confidence: 0.9, flags: 0 },
            sys::vocaret_word {
                text: core::ptr::null(),
                start_ms: 200,
                end_ms: 400,
                confidence: 0.2,
                flags: sys::VOCARET_WORD_FLAG_VOCABULARY | sys::VOCARET_WORD_FLAG_UNCERTAIN,
            },
        ];
        let mut e = raw_event(sys::VOCARET_EVENT_FINAL as i32);
        e.text = text.as_ptr();
        e.words = words.as_ptr();
        e.word_count = 2;
        e.language = [b'e' as _, b'n' as _, 0, 0, 0, 0, 0, 0];
        e.latency_ms = 12;
        // SAFETY: every pointer in `e` is NULL or points at live data above.
        let ev = unsafe { Event::from_raw(&e) };
        let Event::Final(t) = ev else { panic!("not a final: {ev:?}") };
        assert_eq!(t.text, "hi there");
        assert_eq!(t.language, "en");
        assert_eq!(t.latency_ms, 12);
        assert_eq!(t.meta, EventMeta { sequence: 3, generation: 1, utterance_id: 4 });
        assert_eq!(t.words.len(), 2);
        assert_eq!(t.words[1].text, "");
        assert!(t.words[1].vocabulary && t.words[1].uncertain);
        assert!(!t.words[0].vocabulary && !t.words[0].uncertain);
    }

    /// For events whose pointers are all NULL.
    fn conv(e: &sys::vocaret_event) -> Event {
        assert!(e.text.is_null() && e.words.is_null() && e.message.is_null());
        // SAFETY: every pointer in `e` is NULL, which from_raw handles.
        unsafe { Event::from_raw(e) }
    }

    #[test]
    fn from_raw_appended_fields_and_struct_size_gate() {
        let text = std::ffi::CString::new("Hello there.").unwrap();
        let verbatim = std::ffi::CString::new("um hello there.").unwrap();
        let transcript = std::ffi::CString::new("Before. Hello there.").unwrap();
        let um = std::ffi::CString::new("um").unwrap();
        let words = [sys::vocaret_word {
            text: um.as_ptr(),
            start_ms: 0,
            end_ms: 200,
            confidence: 0.9,
            flags: sys::VOCARET_WORD_FLAG_REMOVED,
        }];
        let mut e = raw_event(sys::VOCARET_EVENT_FINAL as i32);
        e.text = text.as_ptr();
        e.verbatim_text = verbatim.as_ptr();
        e.transcript = transcript.as_ptr();
        e.transcript_stable_bytes = 8;
        e.join = sys::VOCARET_JOIN_SENTENCE;
        e.words = words.as_ptr();
        e.word_count = 1;
        // SAFETY: every pointer in `e` is NULL or points at live data above.
        let Event::Final(t) = (unsafe { Event::from_raw(&e) }) else { panic!() };
        assert_eq!(t.verbatim_text, "um hello there.");
        assert_eq!(t.join, Join::Sentence);
        assert_eq!((t.transcript_stable(), t.transcript_unstable()), ("Before. ", "Hello there."));
        assert!(t.words[0].removed && !t.words[0].uncertain);

        e.join = 77;
        // SAFETY: as above.
        let Event::Final(t) = (unsafe { Event::from_raw(&e) }) else { panic!() };
        assert_eq!(t.join, Join::Unknown(77));

        // An older library (smaller struct_size) never has its appended
        // fields read: verbatim falls back to `text`.
        e.struct_size = core::mem::offset_of!(sys::vocaret_event, verbatim_text) as u32;
        // SAFETY: as above.
        let Event::Final(t) = (unsafe { Event::from_raw(&e) }) else { panic!() };
        assert_eq!((t.verbatim_text.as_str(), t.transcript.as_str(), t.join), ("Hello there.", "", Join::First));
    }

    #[test]
    fn transcript_split_on_partial_is_safe() {
        let p = Partial { transcript: "Grüße. hé".into(), transcript_stable_bytes: 3, ..Partial::default() };
        // byte 3 is inside "ü" (bytes 2..4): rounds down.
        assert_eq!((p.transcript_stable(), p.transcript_unstable()), ("Gr", "üße. hé"));
        let p = Partial { transcript: "ab".into(), transcript_stable_bytes: 99, ..Partial::default() };
        assert_eq!((p.transcript_stable(), p.transcript_unstable()), ("ab", ""));
    }

    #[test]
    fn from_raw_other_kinds() {
        let ev = conv(&raw_event(sys::VOCARET_EVENT_PARTIAL as i32));
        assert!(matches!(ev, Event::Partial(ref p) if p.text.is_empty()));
        let mut e = raw_event(sys::VOCARET_EVENT_OVERRUN as i32);
        e.dropped_ms = 250;
        assert!(matches!(conv(&e), Event::Overrun { dropped_ms: 250, .. }));
        let mut e = raw_event(sys::VOCARET_EVENT_ERROR as i32);
        e.status = sys::VOCARET_ERR_BACKEND as i32;
        assert!(matches!(conv(&e), Event::Error(ErrorEvent { error: Error::Backend { .. }, .. })));
        assert!(matches!(conv(&raw_event(99)), Event::Unknown { kind: 99, .. }));
        assert!(matches!(conv(&raw_event(0)), Event::Unknown { kind: 0, .. }));
        assert!(matches!(conv(&raw_event(sys::VOCARET_EVENT_CANCELLED as i32)), Event::Cancelled { .. }));
    }

    #[test]
    fn model_info_from_raw_unterminated() {
        // SAFETY: all-zero is valid.
        let mut m: sys::vocaret_model_info = unsafe { core::mem::zeroed() };
        for c in m.id.iter_mut() {
            *c = b'a' as _;
        }
        m.type_[0] = b't' as _;
        m.multilingual = 1;
        let info = ModelInfo::from_raw(&m);
        assert_eq!(info.id.len(), 64);
        assert_eq!(info.model_type, "t");
        assert!(info.multilingual);
    }
}
