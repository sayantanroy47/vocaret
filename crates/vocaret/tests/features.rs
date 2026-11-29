//! Link-dependent: two-model sessions, phrase commits, callback re-entry, and
//! (when the model files exist) a real whisper model.
#![cfg(not(feature = "no-link"))]

mod common;

use common::*;
use vocaret::{
    CommitPause, Engine, EngineConfig, Error, Event, LogLevel, ModelConfig, SessionConfig, TranscribeRequest, VadMode,
};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const MAIN: &str = "alpha bravo charlie delta echo foxtrot golf hotel india juliet kilo lima mike november oscar papa \
                    quebec romeo sierra tango uniform victor whiskey xray yankee zulu";
const DRAFT: &str = "one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen \
                     seventeen eighteen nineteen twenty";

#[test]
fn two_model_session_partials_from_draft_final_from_main() {
    let engine = engine();
    let main = engine.load_model(&ModelConfig::new("main", format!("fake:{MAIN}"))).expect("main");
    let draft = engine.load_model(&ModelConfig::new("draft", format!("fake:{DRAFT}"))).expect("draft");
    let mut cfg = session_config(&main);
    cfg.partial_model_id = Some(draft.id().to_owned());
    let session = engine.open_session(&cfg).expect("open two-model session");

    // Both models are referenced by the session.
    assert!(matches!(engine.unload_model(&draft), Err(Error::ModelInUse { .. })));
    assert!(matches!(engine.unload_model(&main), Err(Error::ModelInUse { .. })));

    let mut events = Vec::new();
    push_paced(&session, &tone(2500), 100, Duration::from_millis(30), &mut events);
    push_paced(&session, &silence(1200), 100, Duration::from_millis(10), &mut events);
    session.finish().expect("finish");
    events.extend(collect_until(&session, Duration::from_secs(30), is_finished));

    let partials: Vec<&str> = events
        .iter()
        .filter_map(|e| match e {
            Event::Partial(p) => Some(p.text.as_str()),
            _ => None,
        })
        .collect();
    assert!(!partials.is_empty(), "{events:#?}");
    assert!(partials.iter().any(|p| p.starts_with("one two")), "partials should come from the draft: {partials:?}");
    // Without commits nothing settles by agreement in two-model mode.
    for e in &events {
        if let Event::Partial(p) = e {
            assert_eq!(p.stable(), "", "{p:?}");
        }
    }
    let text = finals(&events).join(" ");
    assert!(text.starts_with("alpha bravo"), "final should come from the main model: {text:?}");

    // Unknown draft model is rejected at open.
    let mut bad = session_config(&main);
    bad.partial_model_id = Some("nope".into());
    assert!(matches!(engine.open_session(&bad), Err(Error::ModelNotLoaded { .. })));
}

fn commit_session(engine: &Engine, model: &vocaret::Model, pause: CommitPause) -> vocaret::Session {
    let mut cfg = session_config(model);
    cfg.commit_pause = pause;
    cfg.commit_min_speech_ms = Some(500);
    cfg.endpoint_silence_ms = 800;
    cfg.suppress_hallucinations = false; // long cycling fake output
    engine.open_session(&cfg).expect("open")
}

/// speech 2 s, pause 400 ms (commit, < endpoint), speech 2 s, silence (endpoint)
fn commit_audio() -> Vec<f32> {
    let mut a = tone(2000);
    a.extend(silence(400));
    a.extend(tone(2000));
    a.extend(silence(1500));
    a
}

#[test]
fn phrase_commit_settles_text_and_keeps_one_final() {
    let (engine, model) = engine_with_model(&format!("fake:{MAIN}"));
    let session = commit_session(&engine, &model, CommitPause::Millis(300));
    let mut events = Vec::new();
    push_paced(&session, &commit_audio(), 100, Duration::from_millis(30), &mut events);
    session.finish().expect("finish");
    events.extend(collect_until(&session, Duration::from_secs(30), is_finished));

    let speech_end = events.iter().position(|e| matches!(e, Event::SpeechEnd { .. })).expect("SpeechEnd");
    let finals_: Vec<_> = events.iter().filter(|e| matches!(e, Event::Final(_))).collect();
    assert_eq!(finals_.len(), 1, "one FINAL per utterance even with commits: {events:#?}");
    assert_eq!(events.iter().filter(|e| matches!(e, Event::SpeechEnd { .. })).count(), 1);
    let Some(Event::Final(final_)) = finals_.first() else { unreachable!() };

    // Before the endpoint, a PARTIAL carries settled (committed) text, and
    // that text is a prefix of the FINAL.
    let committed = events
        .iter()
        .take(speech_end)
        .filter_map(|e| match e {
            Event::Partial(p) if !p.stable().is_empty() => Some(p.stable().to_owned()),
            _ => None,
        })
        .next_back()
        .expect("a partial with committed text before SPEECH_END");
    assert!(final_.text.starts_with(committed.trim_end()), "{committed:?} vs {:?}", final_.text);
    assert!(final_.text.starts_with("alpha bravo"), "{:?}", final_.text);
    // The phrases split the script exactly: consecutive words, none repeated.
    let words: Vec<&str> = final_.text.split_whitespace().collect();
    let script: Vec<&str> = MAIN.split_whitespace().collect();
    assert_eq!(&script[..words.len()], &words[..], "{:?}", final_.text);
    assert!(words.len() >= 14, "{:?}", final_.text);
}

#[test]
fn commit_off_settles_nothing_by_commit() {
    let (engine, model) = engine_with_model(&format!("fake:{MAIN}"));
    let session = commit_session(&engine, &model, CommitPause::Off);
    let mut events = Vec::new();
    push_paced(&session, &commit_audio(), 100, Duration::from_millis(30), &mut events);
    session.finish().expect("finish");
    events.extend(collect_until(&session, Duration::from_secs(30), is_finished));
    assert_eq!(events.iter().filter(|e| matches!(e, Event::Final(_))).count(), 1, "{events:#?}");
    assert!(finals(&events)[0].starts_with("alpha bravo"));
}

#[test]
fn commit_settings_are_validated_by_the_core() {
    let (engine, model) = engine_with_model("fake:");
    let mut cfg = session_config(&model);
    cfg.commit_pause = CommitPause::Millis(50); // range 100 .. endpoint-1
    assert!(matches!(engine.open_session(&cfg), Err(Error::InvalidConfig { .. })));
    let mut cfg = session_config(&model);
    cfg.commit_min_speech_ms = Some(100); // range 500..20000
    assert!(matches!(engine.open_session(&cfg), Err(Error::InvalidConfig { .. })));
    let mut cfg = session_config(&model);
    cfg.commit_pause = CommitPause::Millis(0); // sentinel, rejected on the Rust side
    assert!(matches!(engine.open_session(&cfg), Err(Error::InvalidRequest { .. })));
}

/// Review finding 5a: API calls from inside the log handler fail instead of
/// deadlocking or re-entering the library (also on the caller's own thread
/// during a blocking `load_model`).
#[test]
fn api_calls_from_the_log_handler_are_refused() {
    type Slot = Arc<Mutex<Option<(Engine, vocaret::Session)>>>;
    let slot: Slot = Arc::new(Mutex::new(None));
    let results: Arc<Mutex<Vec<String>>> = Arc::new(Mutex::new(Vec::new()));
    let (s2, r2) = (Arc::clone(&slot), Arc::clone(&results));
    let mut cfg = EngineConfig::default().with_log(LogLevel::Debug, move |_level, _line| {
        let handles = s2.lock().unwrap().clone();
        if let Some((engine, session)) = handles {
            let mut r = r2.lock().unwrap();
            r.push(format!("{:?}", engine.stats().map(|_| ())));
            r.push(format!("{:?}", session.level().map(|_| ())));
            r.push(format!("{:?}", engine.load_model(&ModelConfig::new("x", "fake:")).map(|_| ())));
            // These clones are dropped here, inside the callback, while the
            // slot still holds the real handles.
        }
    });
    cfg.num_threads = 1;
    let engine = Engine::new(cfg).expect("engine");
    let model = engine.load_model(&ModelConfig::new("fake", "fake:")).expect("load");
    let session = engine.open_session(&session_config(&model)).expect("open");
    *slot.lock().unwrap() = Some((engine.clone(), session.clone()));

    // Generate log lines: a blocking load (logs on this thread) and some audio.
    let _ = engine.load_model(&ModelConfig::new("fake2", "fake:"));
    session.push_audio(&tone(1000)).expect("push");
    session.finish().expect("finish");
    let _ = collect_until(&session, Duration::from_secs(20), is_finished);

    // Break the cycle (the closure holds engine clones) before shutdown.
    *slot.lock().unwrap() = None;
    engine.shutdown();
    let results = results.lock().unwrap();
    eprintln!("{} API calls attempted from the log handler", results.len());
    for r in results.iter() {
        assert!(r.contains("CallbackReentry"), "{r}");
    }
}

/// A log callback may not call the library, so a session whose last handle
/// is dropped there cannot be closed on the spot. The next API call outside
/// a callback closes it; it does not stay open for the life of the process.
#[test]
fn a_session_dropped_inside_the_log_handler_is_closed_by_the_next_call() {
    use std::sync::atomic::{AtomicBool, Ordering};
    let slot: Arc<Mutex<Option<vocaret::Session>>> = Arc::new(Mutex::new(None));
    let dropped = Arc::new(AtomicBool::new(false));
    let (s2, d2) = (Arc::clone(&slot), Arc::clone(&dropped));
    let mut cfg = EngineConfig::default().with_log(LogLevel::Debug, move |_level, _line| {
        let taken = s2.lock().unwrap().take();
        if let Some(session) = taken {
            drop(session); // the only handle, inside the callback
            d2.store(true, Ordering::SeqCst);
        }
    });
    cfg.num_threads = 1;
    let engine = Engine::new(cfg).expect("engine");
    let model = engine.load_model(&ModelConfig::new("fake", "fake:")).expect("load");
    let session = engine.open_session(&session_config(&model)).expect("open");
    assert_eq!(engine.stats().expect("stats").sessions_open, 1);
    *slot.lock().unwrap() = Some(session);

    // A blocking load logs on this thread: the closure drops the session there.
    let _ = engine.load_model(&ModelConfig::new("fake2", "fake:")).expect("load");
    assert!(dropped.load(Ordering::SeqCst), "no log line arrived during the load");

    // stats() is an API call outside a callback: the session is closed by it.
    let deadline = Instant::now() + Duration::from_secs(10);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(Instant::now() < deadline, "the session dropped in the log handler was never closed");
        thread::sleep(Duration::from_millis(10));
    }
    loop {
        match engine.unload_model(&model) {
            Ok(()) => break,
            Err(Error::ModelInUse { .. }) if Instant::now() < deadline => thread::sleep(Duration::from_millis(10)),
            Err(e) => panic!("unload after the session was closed: {e:?}"),
        }
    }
    engine.shutdown();
}

/// `close()` inside a log callback cannot wake a thread parked in a blocking
/// poll. The next API call outside a callback does.
#[test]
fn a_poll_parked_while_the_session_is_closed_in_the_log_handler_is_released() {
    use std::sync::mpsc;
    let slot: Arc<Mutex<Option<vocaret::Session>>> = Arc::new(Mutex::new(None));
    let s2 = Arc::clone(&slot);
    let mut cfg = EngineConfig::default().with_log(LogLevel::Debug, move |_level, _line| {
        let taken = s2.lock().unwrap().take();
        if let Some(session) = taken {
            session.close();
        }
    });
    cfg.num_threads = 1;
    let engine = Engine::new(cfg).expect("engine");
    let model = engine.load_model(&ModelConfig::new("fake", "fake:")).expect("load");
    let session = engine.open_session(&session_config(&model)).expect("open");

    let (done, ended) = mpsc::channel();
    let poller = {
        let session = session.clone();
        thread::spawn(move || {
            let events = session.blocking_events();
            drop(session); // the iterator does not keep the session open
            let n = events.count();
            let _ = done.send(n);
        })
    };
    thread::sleep(Duration::from_millis(200)); // let it park
    *slot.lock().unwrap() = Some(session.clone());
    let _ = engine.load_model(&ModelConfig::new("fake2", "fake:")).expect("load");
    assert!(slot.lock().unwrap().is_none(), "no log line arrived during the load");
    assert!(session.is_closed());

    let _ = engine.stats(); // any API call outside a callback
    ended.recv_timeout(Duration::from_secs(10)).expect("the parked poll was not released");
    poller.join().expect("poller");
    drop(session);
    engine.shutdown();
}

// ---------------------------------------------------------------------------
// Real model (whisper backend). Runs when models/ggml-tiny.bin exists, or
// VOCARET_TEST_MODEL points at a model; VOCARET_SKIP_REAL_MODEL=1 skips.
// ---------------------------------------------------------------------------

fn repo_file(rel: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("..").join("..").join(rel)
}

fn real_model() -> Option<PathBuf> {
    if std::env::var_os("VOCARET_SKIP_REAL_MODEL").is_some() {
        return None;
    }
    let p =
        std::env::var_os("VOCARET_TEST_MODEL").map(PathBuf::from).unwrap_or_else(|| repo_file("models/ggml-tiny.bin"));
    if p.is_file() && !vocaret::build_info().contains("fake-only") {
        Some(p)
    } else {
        eprintln!(
            "skipping real-model test: {} missing or no whisper backend ({})",
            p.display(),
            vocaret::build_info()
        );
        None
    }
}

fn read_wav_mono16(path: &PathBuf) -> (u32, Vec<i16>) {
    let b = std::fs::read(path).expect("wav");
    assert_eq!(&b[0..4], b"RIFF");
    let mut pos = 12;
    let mut rate = 0u32;
    while pos + 8 <= b.len() {
        let len = u32::from_le_bytes([b[pos + 4], b[pos + 5], b[pos + 6], b[pos + 7]]) as usize;
        let body = &b[pos + 8..(pos + 8 + len).min(b.len())];
        match &b[pos..pos + 4] {
            b"fmt " => {
                assert_eq!(u16::from_le_bytes([body[2], body[3]]), 1, "mono only");
                assert_eq!(u16::from_le_bytes([body[14], body[15]]), 16, "16-bit only");
                rate = u32::from_le_bytes([body[4], body[5], body[6], body[7]]);
            }
            b"data" => return (rate, body.chunks_exact(2).map(|s| i16::from_le_bytes([s[0], s[1]])).collect()),
            _ => {}
        }
        pos += 8 + len + (len & 1);
    }
    panic!("no data chunk");
}

#[test]
fn real_model_transcribes_speech() {
    let Some(model_path) = real_model() else { return };
    // Silero is built into the library: no VAD file. An external one only
    // overrides it (exercised by a second engine below if the file exists).
    let mut cfg = EngineConfig::default();
    cfg.num_threads = 2;
    let engine = Engine::new(cfg).expect("engine");
    let model = engine.load_model(&ModelConfig::new("tiny", model_path.to_string_lossy())).expect("load tiny");
    let info = engine.model_info(&model).expect("info");
    assert!(info.multilingual && info.audio_layers > 0, "{info:?}");
    assert_eq!(info.family, "whisper");
    assert!(info.capabilities.language_select && info.capabilities.prompt, "{info:?}");

    for vad in [VadMode::Energy, VadMode::Silero, VadMode::Auto] {
        let (rate, pcm) = read_wav_mono16(&repo_file("native/tests/samples/a.wav"));
        let mut sc = SessionConfig::new(model.id());
        sc.input_sample_rate = rate;
        sc.vad_mode = vad;
        sc.word_details = true;
        let session = engine.open_session(&sc).expect("open");
        let mut req = TranscribeRequest::from_i16(pcm, rate);
        req.samples_i16.extend(std::iter::repeat(0).take(rate as usize)); // trailing second of silence
        let resp = session.transcribe(&req).expect("transcribe");
        eprintln!("tiny ({vad:?}) on a.wav: {:?} ({} ms audio, {} ms wall)", resp.text, resp.audio_ms, resp.wall_ms);
        assert!(resp.text.split_whitespace().count() >= 3, "{resp:#?}");
        let words = &resp.utterances[0].words;
        assert!(!words.is_empty() && words.iter().all(|w| w.end_ms >= w.start_ms), "{words:#?}");
    }

    // An external Silero file still overrides the built-in one.
    let silero = repo_file("models/ggml-silero-v6.2.0.bin");
    if silero.is_file() {
        let mut cfg = EngineConfig::default();
        cfg.num_threads = 2;
        cfg.vad_model_path = Some(silero);
        let engine = Engine::new(cfg).expect("engine with external VAD");
        let model = engine.load_model(&ModelConfig::new("tiny", model_path.to_string_lossy())).expect("load");
        let mut sc = SessionConfig::new(model.id());
        sc.vad_mode = VadMode::Silero;
        engine.open_session(&sc).expect("open with external Silero");
    }
}

/// Parakeet runs behind the same API. Needs `models/ggml-parakeet-ultra-q6_k.bin`
/// (or `VOCARET_TEST_PARAKEET_MODEL`); skipped when the file or the backend is missing.
#[test]
fn parakeet_model_transcribes_speech() {
    if std::env::var_os("VOCARET_SKIP_REAL_MODEL").is_some() || !vocaret::build_info().contains("parakeet") {
        return;
    }
    // The product model is Parakeet Ultra q6_k; fall back to TDT 0.6b v3.
    let model_path = std::env::var_os("VOCARET_TEST_PARAKEET_MODEL").map(PathBuf::from).unwrap_or_else(|| {
        let ultra = repo_file("models/ggml-parakeet-ultra-q6_k.bin");
        if ultra.is_file() {
            ultra
        } else {
            repo_file("models/ggml-parakeet-tdt-0.6b-v3-q4_k.bin")
        }
    });
    if !model_path.is_file() {
        eprintln!("skipping: {} missing", model_path.display());
        return;
    }
    let mut cfg = EngineConfig::default();
    cfg.num_threads = 2;
    let engine = Engine::new(cfg).expect("engine");
    let model = engine.load_model(&ModelConfig::new("parakeet", model_path.to_string_lossy())).expect("load parakeet");
    let info = engine.model_info(&model).expect("info");
    assert_eq!(info.family, "parakeet", "{info:?}");
    assert!(!info.capabilities.language_select && info.capabilities.vocabulary_bias, "{info:?}");

    let (rate, pcm) = read_wav_mono16(&repo_file("native/tests/samples/a.wav"));
    let mut sc = SessionConfig::new(model.id());
    sc.input_sample_rate = rate;
    sc.languages = vec!["en".into(), "de".into()];
    sc.word_details = true;
    let session = engine.open_session(&sc).expect("open");
    let mut req = TranscribeRequest::from_i16(pcm, rate);
    req.samples_i16.extend(std::iter::repeat(0).take(rate as usize));
    let resp = session.transcribe(&req).expect("transcribe");
    eprintln!(
        "{} on a.wav: transcript {:?}, verbatim {:?} ({} ms audio, {} ms wall)",
        model_path.display(),
        resp.transcript,
        resp.utterances.iter().map(|u| u.verbatim_text.as_str()).collect::<Vec<_>>(),
        resp.audio_ms,
        resp.wall_ms
    );
    assert!(resp.text.split_whitespace().count() >= 3, "{resp:#?}");
    assert_eq!(resp.utterances[0].language, "en", "{resp:#?}");
    assert_eq!(resp.transcript, resp.utterances.last().map(|u| u.transcript.clone()).unwrap_or_default());
    assert!(resp.transcript.to_lowercase().contains("session"), "{resp:#?}");
    assert_eq!(resp.utterances[0].join, vocaret::Join::First);

    // Self-correction is on by default: "to readies, no wait, actually Postgres".
    assert!(!resp.transcript.contains("no wait") && !resp.transcript.contains("actually"), "{resp:#?}");
    assert!(resp.transcript.contains("store to Postgres"), "{resp:#?}");
    assert!(resp.utterances.iter().any(|u| u.verbatim_text.contains("no wait")), "{resp:#?}");

    // Without it the correction stays in the text.
    let mut sc2 = sc.clone();
    sc2.cleanup = vocaret::Cleanup::Custom(vocaret::CleanupFlags::DEFAULT.with_self_correction(false));
    let session = engine.open_session(&sc2).expect("open");
    let resp2 = session.transcribe(&req).expect("transcribe");
    eprintln!("without self_correction: {:?}", resp2.transcript);
    assert!(resp2.transcript.contains("no wait"), "{resp2:#?}");
}
