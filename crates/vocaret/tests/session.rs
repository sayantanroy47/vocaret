//! Link-dependent: blocking API against the core's fake backend.
#![cfg(not(feature = "no-link"))]

mod common;

use common::*;
use vocaret::{Context, Error, Event, OverrunPolicy, SessionState, TranscribeRequest};
use std::sync::{Arc, Barrier};
use std::thread;
use std::time::{Duration, Instant};

#[test]
fn version_and_abi() {
    assert_eq!(vocaret::abi_version(), vocaret::ABI_VERSION);
    assert!(!vocaret::version().is_empty());
    let _ = vocaret::build_info();
    assert!(!vocaret::status_string(23).is_empty());
}

#[test]
fn lifecycle_partials_then_final_then_finished() {
    let (engine, model) = engine_with_model("fake:");
    let info = engine.model_info(&model).expect("model info");
    assert_eq!(info.id, "fake");
    assert_eq!(info.family, "fake");
    let session = engine.open_session(&session_config(&model)).expect("open");
    assert_eq!(engine.stats().expect("stats").sessions_open, 1);

    let mut events = Vec::new();
    push_paced(&session, &silence(300), 100, Duration::from_millis(10), &mut events);
    push_paced(&session, &tone(2000), 100, Duration::from_millis(25), &mut events);
    push_paced(&session, &silence(1200), 100, Duration::from_millis(10), &mut events);
    session.finish().expect("finish");
    events.extend(collect_until(&session, Duration::from_secs(20), is_finished));

    let start = events.iter().position(|e| matches!(e, Event::SpeechStart { .. })).expect("SpeechStart");
    let first_partial = events.iter().position(|e| matches!(e, Event::Partial(_))).expect("at least one Partial");
    let final_at = events.iter().position(|e| matches!(e, Event::Final(_))).expect("a Final");
    assert!(start < first_partial && first_partial < final_at, "{events:#?}");
    assert!(matches!(events.last(), Some(Event::Finished { .. })));

    // Sequence numbers strictly increase.
    let seqs: Vec<u64> = events.iter().map(|e| e.meta().sequence).collect();
    assert!(seqs.windows(2).all(|w| w[0] < w[1]), "{seqs:?}");

    // Partials: stable prefix never panics and is a prefix of the text.
    for e in &events {
        if let Event::Partial(p) = e {
            assert!(p.text.starts_with(p.stable()));
            assert_eq!(format!("{}{}", p.stable(), p.unstable()), p.text);
        }
    }

    let texts = finals(&events);
    let text = texts.iter().find(|t| !t.is_empty()).expect("non-empty final");
    assert!(text.starts_with("the quick brown"), "{text:?}");
    // ~2.2-2.9 s of utterance audio -> 8..11 words.
    let words = text.split_whitespace().count();
    assert!((6..=12).contains(&words), "{words} words in {text:?}");

    // After finish, audio is refused until reset.
    assert!(matches!(session.push_audio(&tone(100)), Err(Error::InvalidState { .. })));
    assert!(matches!(session.push_audio(&[]), Err(Error::InvalidState { .. })), "zero-length push too");
}

#[test]
fn custom_script_and_context() {
    let (engine, model) = engine_with_model("fake:alpha beta gamma delta epsilon zeta eta theta");
    let session = engine.open_session(&session_config(&model)).expect("open");
    session
        .set_context(&Context::new().with_preceding_text("Greek letters: ").with_vocabulary(["alpha", "beta"]))
        .expect("set_context");
    let mut events = Vec::new();
    push_paced(&session, &tone(1500), 100, Duration::ZERO, &mut events);
    session.finish().expect("finish");
    events.extend(collect_until(&session, Duration::from_secs(20), is_finished));
    let text = finals(&events).join(" ");
    assert!(text.starts_with("alpha beta"), "{text:?}");
}

#[test]
fn reset_starts_a_new_generation() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut before = Vec::new();
    push_paced(&session, &tone(1000), 100, Duration::ZERO, &mut before);
    let gen0 = before.iter().map(|e| e.meta().generation).max().unwrap_or(0);

    session.reset().expect("reset");
    assert_eq!(session.level().expect("level").audio_ms, 0);
    let mut after = Vec::new();
    push_paced(&session, &tone(1500), 100, Duration::ZERO, &mut after);
    push_paced(&session, &silence(1000), 100, Duration::ZERO, &mut after);
    session.finish().expect("finish");
    after.extend(collect_until(&session, Duration::from_secs(20), is_finished));
    let gens: Vec<u32> = after.iter().map(|e| e.meta().generation).collect();
    assert!(gens.iter().all(|&g| g == gens[0]), "{gens:?}");
    assert!(gens[0] > gen0 || (before.is_empty() && gens[0] >= 1), "{gen0} -> {gens:?}");
    assert!(finals(&after).iter().any(|t| t.starts_with("the quick")));

    // Reset is valid in every state, including after finish.
    session.reset().expect("reset after finish");
    session.push_audio(&tone(100)).expect("push after reset");
}

#[test]
fn flush_ends_the_utterance_now_and_keeps_listening() {
    let (engine, model) = engine_with_model("fake:");
    let mut cfg = session_config(&model);
    cfg.partials = false;
    cfg.endpoint_silence_ms = 3000; // an endpoint would need 3 s of silence
    let session = engine.open_session(&cfg).expect("open");
    let is_flushed = |e: &Event| matches!(e, Event::Flushed { .. });

    // Nothing said yet: the flush is still answered.
    session.flush().expect("flush");
    let events = collect_until(&session, Duration::from_secs(10), is_flushed);
    assert!(matches!(events.as_slice(), [Event::Flushed { .. }]), "{events:#?}");

    // Mid-utterance: the final arrives without the endpoint wait, then Flushed.
    let mut events = Vec::new();
    push_paced(&session, &tone(1000), 100, Duration::ZERO, &mut events);
    let started = Instant::now();
    session.flush().expect("flush");
    events.extend(collect_until(&session, Duration::from_secs(10), is_flushed));
    assert!(started.elapsed() < Duration::from_millis(2000), "waited {:?}: {events:#?}", started.elapsed());
    let first = finals(&events);
    assert_eq!(first.len(), 1, "{events:#?}");
    assert!(first[0].starts_with("the quick"), "{first:?}");
    let pos = |want: fn(&Event) -> bool| events.iter().position(want).expect("event present");
    assert!(pos(|e| matches!(e, Event::SpeechEnd { .. })) < pos(|e| matches!(e, Event::Final(_))), "{events:#?}");
    assert!(matches!(events.last(), Some(Event::Flushed { .. })), "{events:#?}");
    assert_eq!(session.level().expect("level").state, SessionState::Listening);

    // The take goes on: next utterance, same generation, the transcript continues.
    let mut events = Vec::new();
    push_paced(&session, &tone(1000), 100, Duration::ZERO, &mut events);
    session.flush().expect("flush");
    events.extend(collect_until(&session, Duration::from_secs(10), is_flushed));
    let second: Vec<_> = events.iter().filter_map(|e| if let Event::Final(t) = e { Some(t) } else { None }).collect();
    assert_eq!(second.len(), 1, "{events:#?}");
    assert_eq!(second[0].meta.utterance_id, 2);
    assert_eq!(second[0].meta.generation, 0);
    assert!(second[0].transcript.starts_with(&first[0]) && second[0].transcript.len() > first[0].len(), "{:?}", second[0]);

    // Refused once the session takes no more audio.
    session.finish().expect("finish");
    assert!(matches!(session.flush(), Err(Error::InvalidState { .. })));
    collect_until(&session, Duration::from_secs(10), is_finished);
    session.reset().expect("reset");
    session.flush().expect("flush after reset");
}

#[test]
fn cancel_yields_cancelled_and_refuses_audio() {
    let (engine, model) = engine_with_model("fake:delay=200:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut events = Vec::new();
    push_paced(&session, &tone(1500), 100, Duration::ZERO, &mut events);
    session.cancel().expect("cancel");
    session.cancel().expect("cancel is idempotent");
    let events = collect_until(&session, Duration::from_secs(10), |e| matches!(e, Event::Cancelled { .. }));
    assert!(finals(&events).is_empty(), "{events:#?}");
    assert!(matches!(session.push_audio(&tone(100)), Err(Error::InvalidState { .. })));
    assert_eq!(session.level().expect("level").state, SessionState::Cancelled);
    session.reset().expect("reset");
    session.push_audio(&tone(100)).expect("push after reset");
}

#[test]
fn dropping_a_session_mid_decode_is_non_blocking() {
    let (engine, model) = engine_with_model("fake:delay=1500:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut events = Vec::new();
    push_paced(&session, &tone(2000), 200, Duration::ZERO, &mut events);
    push_paced(&session, &silence(1000), 200, Duration::ZERO, &mut events);
    if !events.iter().any(|e| matches!(e, Event::SpeechEnd { .. })) {
        collect_until(&session, Duration::from_secs(10), |e| matches!(e, Event::SpeechEnd { .. }));
    }
    // The final decode (1.5 s) is now in flight.
    let t = Instant::now();
    drop(session);
    let took = t.elapsed();
    // Close is non-blocking (native: < 50 ms); generous margin for a loaded CI box.
    assert!(took < Duration::from_secs(2), "close took {took:?}");

    // The engine is fine afterwards.
    let deadline = Instant::now() + Duration::from_secs(5);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(Instant::now() < deadline, "session not released");
        thread::sleep(Duration::from_millis(10));
    }
    let again = engine.open_session(&session_config(&model)).expect("reopen");
    again.push_audio(&tone(100)).expect("push");
}

#[test]
fn session_outlives_engine() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let clone = engine.clone();
    session.push_audio(&silence(200)).expect("push");
    drop(engine);
    assert!(clone.is_alive(), "a clone keeps the engine alive");
    drop(clone); // last clone: destroys the native engine

    assert!(matches!(session.push_audio(&tone(100)), Err(Error::Shutdown { .. })));
    assert!(matches!(session.finish(), Err(Error::Shutdown { .. })));
    assert!(matches!(session.level(), Err(Error::Shutdown { .. })));
    // Anything still queued is delivered, then SHUTDOWN.
    let t = Instant::now();
    loop {
        match session.next_event(Some(Duration::from_secs(10))) {
            Ok(Some(_)) => continue,
            Err(Error::Shutdown { .. }) => break,
            other => panic!("{other:?}"),
        }
    }
    assert!(t.elapsed() < Duration::from_secs(5), "poll should fail fast after shutdown");
    let mut it = session.blocking_events();
    assert!(it.next().is_none(), "the iterator ends quietly on shutdown");
    assert!(matches!(it.ended_by(), Some(Error::Shutdown { .. })));
    drop(session);
}

#[test]
fn final_decoded_before_engine_drop_is_still_delivered() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut audio = tone(1500);
    audio.extend(silence(1000));
    session.push_audio(&audio).expect("push");
    session.finish().expect("finish");
    // Let the fake decode finish and queue FINAL + FINISHED without polling.
    let deadline = Instant::now() + Duration::from_secs(20);
    while engine.stats().expect("stats").decodes_total == 0 || engine.stats().expect("stats").decodes_queued != 0 {
        assert!(Instant::now() < deadline);
        thread::sleep(Duration::from_millis(20));
    }
    thread::sleep(Duration::from_millis(500));
    drop(engine);

    let mut got = Vec::new();
    let mut it = session.blocking_events();
    for ev in &mut it {
        got.push(ev);
    }
    assert!(finals(&got).iter().any(|t| t.starts_with("the quick")), "{got:#?}");
    assert!(matches!(got.last(), Some(Event::Finished { .. })), "{got:#?}");
    // After the drain: SHUTDOWN.
    assert!(matches!(session.next_event(None), Err(Error::Shutdown { .. })));
}

#[test]
fn close_ends_every_waiter() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let (tx, rx) = std::sync::mpsc::channel::<&'static str>();
    let blocking = {
        let (s, tx) = (session.clone(), tx.clone());
        thread::spawn(move || {
            let r = s.next_event(None);
            assert!(matches!(r, Err(Error::Closed)), "{r:?}");
            tx.send("next_event").ok();
        })
    };
    let iter = {
        let (s, tx) = (session.clone(), tx.clone());
        thread::spawn(move || {
            let mut it = s.blocking_events();
            drop(s); // the iterator must not keep the session open by itself
            assert!(it.next().is_none());
            assert!(matches!(it.ended_by(), Some(Error::Closed)));
            tx.send("blocking_events").ok();
        })
    };
    thread::sleep(Duration::from_millis(300)); // let both park
    session.close();
    session.close(); // idempotent
    for _ in 0..2 {
        rx.recv_timeout(Duration::from_secs(10)).expect("a waiter did not wake on close");
    }
    blocking.join().expect("next_event thread");
    iter.join().expect("iterator thread");
    assert!(session.is_closed());
    assert!(matches!(session.push_audio(&tone(10)), Err(Error::Closed)));
    assert!(matches!(session.level(), Err(Error::Closed)));
    let deadline = Instant::now() + Duration::from_secs(10);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(Instant::now() < deadline, "native session not closed");
        thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn blocking_iterator_ends_when_other_handles_drop_and_after_finished() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut audio = tone(1500);
    audio.extend(silence(1000));
    session.push_audio(&audio).expect("push");
    session.finish().expect("finish");
    let got: Vec<Event> = session.blocking_events().collect();
    assert!(matches!(got.last(), Some(Event::Finished { .. })), "{got:#?}");

    // An iterator alone does not keep the session alive: dropping the last
    // Session handle ends it.
    let it = session.blocking_events();
    let waiter = thread::spawn(move || {
        let mut it = it;
        let n = it.by_ref().count();
        (n, it.ended_by().cloned())
    });
    thread::sleep(Duration::from_millis(300));
    drop(session);
    let (n, why) = waiter.join().expect("waiter");
    assert_eq!(n, 0);
    assert_eq!(why, Some(Error::Closed));
    let deadline = Instant::now() + Duration::from_secs(10);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(Instant::now() < deadline, "native session not closed");
        thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn explicit_shutdown_and_engine_calls_after_it() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    engine.shutdown();
    engine.shutdown(); // idempotent
    assert!(!engine.is_alive());
    assert!(matches!(engine.stats(), Err(Error::Shutdown { .. })));
    assert!(matches!(engine.open_session(&session_config(&model)), Err(Error::Shutdown { .. })));
    assert!(matches!(session.push_audio(&tone(10)), Err(Error::Shutdown { .. })));
}

#[test]
fn unload_refused_while_in_use() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    assert!(matches!(engine.unload_model(&model), Err(Error::ModelInUse { .. })));
    drop(session);
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        match engine.unload_model(&model) {
            Ok(()) => break,
            Err(Error::ModelInUse { .. }) if Instant::now() < deadline => thread::sleep(Duration::from_millis(10)),
            Err(e) => panic!("{e}"),
        }
    }
    assert!(matches!(engine.open_session(&session_config(&model)), Err(Error::ModelNotLoaded { .. })));
    assert!(matches!(engine.unload_model("nope"), Err(Error::ModelNotLoaded { .. })));
}

#[test]
fn level_follows_input() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    assert_eq!(session.level().expect("level").audio_ms, 0);
    session.push_audio(&silence(1000)).expect("push");
    let quiet = session.level().expect("level");
    assert_eq!(quiet.audio_ms, 1000);
    session.push_audio(&tone(500)).expect("push");
    let loud = session.level().expect("level");
    assert_eq!(loud.audio_ms, 1500);
    assert!(loud.rms > quiet.rms, "{quiet:?} vs {loud:?}");
    assert!(loud.peak > quiet.peak, "{quiet:?} vs {loud:?}");
    assert!(loud.bands.iter().any(|&b| b > 0.0), "{loud:?}");
    for v in [loud.rms, loud.peak, loud.speech_prob].into_iter().chain(loud.bands) {
        assert!((0.0..=1.0).contains(&v), "{loud:?}");
    }
}

/// The level decays to zero when no audio arrives (> ~100 ms) and is cleared
/// on finish/cancel, so a UI can simply read it every frame.
#[test]
fn level_decays_without_audio_and_clears_on_finish() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    session.push_audio(&tone(500)).expect("push");
    let loud = session.level().expect("level");
    assert!(loud.rms > 0.1, "{loud:?}");
    thread::sleep(Duration::from_millis(1500)); // generous: the machine is shared
    let idle = session.level().expect("level");
    assert!(idle.rms < loud.rms / 4.0 && idle.peak < loud.peak, "level did not decay: {loud:?} -> {idle:?}");
    assert_eq!(idle.audio_ms, 500, "audio_ms still counts what was pushed");
    session.push_audio(&tone(300)).expect("push");
    assert!(session.level().expect("level").rms > 0.1);
    session.finish().expect("finish");
    let done = session.level().expect("level");
    assert!(done.rms == 0.0 && done.peak == 0.0, "cleared on finish: {done:?}");
    session.reset().expect("reset");
    session.push_audio(&tone(300)).expect("push");
    session.cancel().expect("cancel");
    let cancelled = session.level().expect("level");
    assert!(cancelled.rms == 0.0 && cancelled.peak == 0.0, "cleared on cancel: {cancelled:?}");
}

/// Close wakes a thread parked in an infinite wait at once (vocaret_session_wake).
#[test]
fn close_wakes_an_infinite_wait_promptly() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let s2 = session.clone();
    let waiter = thread::spawn(move || {
        let r = s2.next_event(None);
        (r, Instant::now())
    });
    thread::sleep(Duration::from_millis(300));
    let closed_at = Instant::now();
    session.close();
    let (r, returned_at) = waiter.join().expect("waiter");
    assert!(matches!(r, Err(Error::Closed)), "{r:?}");
    let took = returned_at.saturating_duration_since(closed_at);
    assert!(took < Duration::from_secs(2), "waiter took {took:?} after close");
    drop(session);
    let deadline = Instant::now() + Duration::from_secs(10);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(Instant::now() < deadline, "native session not closed");
        thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn i16_input() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let pcm: Vec<i16> = tone(1500).iter().map(|s| (s * 32767.0) as i16).collect();
    for chunk in pcm.chunks(1600) {
        session.push_audio_i16(chunk).expect("push");
    }
    session.finish().expect("finish");
    let events = collect_until(&session, Duration::from_secs(20), is_finished);
    assert!(finals(&events).iter().any(|t| t.starts_with("the quick")), "{events:#?}");
}

#[test]
fn overrun_reject_and_back_off() {
    let (engine, model) = engine_with_model("fake:delay=50:");
    let mut cfg = session_config(&model);
    cfg.max_buffered_audio_ms = 2000;
    cfg.overrun_policy = OverrunPolicy::Reject;
    let session = engine.open_session(&cfg).expect("open");

    // A single push larger than the buffer can never fit.
    match session.push_audio(&tone(3000)) {
        Err(e) => assert!(e.is_overrun(), "{e:?}"),
        Ok(()) => panic!("3 s push into a 2 s buffer was accepted"),
    }
    assert_eq!(session.level().expect("level").audio_ms, 0, "a rejected push takes nothing");

    // Pushing as fast as possible with back-off gets everything in.
    let mut events = Vec::new();
    let mut overruns = 0usize;
    let audio = tone(20_000);
    for chunk in audio.chunks(ms_samples(500)) {
        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            match session.push_audio(chunk) {
                Ok(()) => break,
                Err(e) if e.is_overrun() => {
                    overruns += 1;
                    assert!(Instant::now() < deadline);
                    if let Some(ev) = session.next_event(Some(Duration::from_millis(10))).expect("poll") {
                        events.push(ev);
                    }
                }
                Err(e) => panic!("{e}"),
            }
        }
    }
    assert_eq!(session.level().expect("level").audio_ms, 20_000);
    eprintln!("overruns while pushing 20 s as fast as possible: {overruns}");
    session.finish().expect("finish");
    collect_until(&session, Duration::from_secs(60), is_finished);
}

#[test]
fn overrun_drop_oldest_queues_an_event() {
    let (engine, model) = engine_with_model("fake:delay=50:");
    let mut cfg = session_config(&model);
    cfg.max_buffered_audio_ms = 2000;
    cfg.overrun_policy = OverrunPolicy::DropOldest;
    let session = engine.open_session(&cfg).expect("open");
    session.push_audio(&tone(3000)).expect("drop-oldest accepts");
    let events = collect_until(&session, Duration::from_secs(10), |e| matches!(e, Event::Overrun { .. }));
    match events.last() {
        Some(Event::Overrun { dropped_ms, .. }) => assert!(*dropped_ms > 0),
        other => panic!("{other:?}"),
    }
}

#[test]
fn many_threads_share_one_session() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    const THREADS: usize = 8;
    const CHUNKS: usize = 25;
    const CHUNK_MS: u32 = 40;
    let barrier = Arc::new(Barrier::new(THREADS + 1));

    let consumer = {
        let session = session.clone();
        thread::spawn(move || collect_until(&session, Duration::from_secs(60), is_finished))
    };
    let producers: Vec<_> = (0..THREADS)
        .map(|_| {
            let session = session.clone();
            let barrier = Arc::clone(&barrier);
            thread::spawn(move || {
                let chunk = tone(CHUNK_MS);
                barrier.wait();
                for _ in 0..CHUNKS {
                    loop {
                        match session.push_audio(&chunk) {
                            Ok(()) => break,
                            Err(e) if e.is_overrun() => thread::sleep(Duration::from_millis(5)),
                            Err(e) => panic!("{e}"),
                        }
                    }
                    let _ = session.level().expect("level from producer");
                }
            })
        })
        .collect();
    barrier.wait();
    for p in producers {
        p.join().expect("producer");
    }
    let total = (THREADS * CHUNKS) as u64 * u64::from(CHUNK_MS);
    assert_eq!(session.level().expect("level").audio_ms, total);
    session.finish().expect("finish");
    let events = consumer.join().expect("consumer");
    assert!(matches!(events.last(), Some(Event::Finished { .. })));
}

#[test]
fn transcribe_one_shot() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut audio = tone(2000);
    audio.extend(silence(1000));
    audio.extend(tone(1500));
    let resp = session.transcribe(&TranscribeRequest::from_f32(audio, RATE)).expect("transcribe");
    assert_eq!(resp.audio_ms, 4500);
    assert!(!resp.utterances.is_empty());
    assert!(resp.text.starts_with("the quick"), "{resp:?}");
    assert_eq!(resp.text, resp.utterances.iter().map(|t| t.text.as_str()).collect::<Vec<_>>().join(" "));

    // Reusable: transcribe resets first.
    let resp2 = session.transcribe(&TranscribeRequest::from_i16(vec![0; 16_000], 0)).expect("transcribe silence");
    assert!(resp2.text.is_empty(), "{resp2:?}");

    assert!(matches!(
        session.transcribe(&TranscribeRequest::from_f32(vec![0.0; 10], 44_100)),
        Err(Error::InvalidRequest { .. })
    ));
}

#[test]
fn engine_logging_reaches_the_closure_and_stops_after_destroy() {
    use vocaret::{EngineConfig, LogLevel, ModelConfig};
    use std::sync::atomic::{AtomicUsize, Ordering};
    let count = Arc::new(AtomicUsize::new(0));
    let c = Arc::clone(&count);
    let mut cfg = EngineConfig::default().with_log(LogLevel::Debug, move |_level, _line| {
        c.fetch_add(1, Ordering::SeqCst);
    });
    cfg.num_threads = 1;
    let engine = vocaret::Engine::new(cfg).expect("engine");
    let _ = engine.load_model(&ModelConfig::new("fake", "fake:")).expect("load");
    engine.shutdown();
    let after = count.load(Ordering::SeqCst);
    thread::sleep(Duration::from_millis(100));
    assert_eq!(count.load(Ordering::SeqCst), after, "log callback ran after destroy returned");
    eprintln!("{after} log lines at debug level");
}

#[test]
fn bad_configs_are_reported() {
    let (engine, model) = engine_with_model("fake:");
    let mut cfg = session_config(&model);
    cfg.max_utterance_ms = 100; // range is 2000..28000
    assert!(matches!(engine.open_session(&cfg), Err(Error::InvalidConfig { .. })));
    let mut cfg = session_config(&model);
    cfg.model_id = "missing".into();
    assert!(matches!(engine.open_session(&cfg), Err(Error::ModelNotLoaded { .. })));
    let mut cfg = session_config(&model);
    cfg.model_id = "nul\0inside".into();
    assert!(matches!(engine.open_session(&cfg), Err(Error::InteriorNul { .. })));
    assert!(matches!(engine.load_model(&vocaret::ModelConfig::new("fake", "fake:")), Err(Error::ModelExists { .. })));
    // Languages: an unknown code is a config error; a known code the model
    // can't transcribe is "unsupported".
    let mut cfg = session_config(&model);
    cfg.languages = vec!["zz".into()];
    assert!(matches!(engine.open_session(&cfg), Err(Error::InvalidConfig { .. })));
    // One code per entry: several codes in one entry, or an empty entry, are
    // refused here rather than passed on; surrounding spaces are not an error.
    for bad in ["en,de", "", "  "] {
        let cfg = session_config(&model).with_languages([bad]);
        assert!(matches!(engine.open_session(&cfg), Err(Error::InvalidRequest { .. })), "{bad:?}");
    }
    let cfg = session_config(&model).with_languages(["en", " de "]);
    assert!(engine.open_session(&cfg).is_ok());
    let en_only =engine.load_model(&vocaret::ModelConfig::new("en-only", "fake:multilingual=0:")).expect("load");
    let mut cfg = session_config(&en_only);
    cfg.languages = vec!["de".into()];
    assert!(matches!(engine.open_session(&cfg), Err(Error::Unsupported { .. })));
    let err = engine.load_model(&vocaret::ModelConfig::new("x", "definitely/missing/model.bin")).unwrap_err();
    assert!(matches!(err, Error::ModelNotFound { .. }), "{err:?}");
}

/// Failed decodes are reported, not fatal.
///
/// What is asserted is what holds at any speed. The audio is pushed far
/// faster than real time, so how the library's threads interleave with this
/// one decides two things:
/// - how many ERROR events arrive: undelivered ERRORs coalesce in the event
///   queue and the latest is kept (header, `max_queued_events`), so three
///   failed utterances give one to three events, the last for utterance 3;
/// - with `fail=2` (every second backend call fails), which utterances fail:
///   a failed speculative decode is hidden by the regular decode that
///   follows it, a failed regular decode is not, and whether an utterance
///   gets a speculative decode at all depends on a worker being free in time.
///
/// The mixed case with exact counts is covered by the `Collector` unit test.
#[test]
fn transcribe_reports_failed_decodes_instead_of_failing() {
    let three_utterances = || {
        let mut audio = Vec::new();
        for _ in 0..3 {
            audio.extend(tone(1000));
            audio.extend(silence(1600));
        }
        TranscribeRequest::from_f32(audio, RATE)
    };

    // Every decode fails.
    let (engine, model) = engine_with_model("fake:fail=1:");
    let session = engine.open_session(&cfg_for(&model)).expect("open");
    let resp = session.transcribe(&three_utterances()).expect("transcribe must not fail");
    assert!((1..=3).contains(&resp.errors.len()), "at least the latest ERROR, at most one per utterance: {resp:#?}");
    assert_eq!(resp.errors.last().map(|e| e.meta.utterance_id), Some(3), "the latest ERROR is kept: {resp:#?}");
    assert!(resp.errors.iter().all(|e| matches!(e.error, Error::Backend { .. })), "{resp:#?}");
    assert!(resp.utterances.is_empty() && resp.transcript.is_empty(), "{resp:#?}");
    // The session is still usable afterwards (header: ERROR != SHUTDOWN).
    session.reset().expect("reset");
    session.push_audio(&tone(100)).expect("push");

    // Some decodes fail: what decoded is kept, what failed is reported.
    let (engine, model) = engine_with_model("fake:fail=2:");
    let session = engine.open_session(&cfg_for(&model)).expect("open");
    let resp = session.transcribe(&three_utterances()).expect("transcribe");
    // The first backend call succeeds, so utterance 1 always decodes.
    assert!((1..=3).contains(&resp.utterances.len()), "{resp:#?}");
    assert_eq!(resp.utterances[0].meta.utterance_id, 1, "{resp:#?}");
    assert!(resp.utterances.iter().all(|u| !u.text.is_empty()), "{resp:#?}");
    assert_eq!(resp.errors.is_empty(), resp.utterances.len() == 3, "an utterance is missing exactly when an ERROR says so: {resp:#?}");
    assert!(resp.errors.iter().all(|e| matches!(e.error, Error::Backend { .. })), "{resp:#?}");
    assert_eq!(resp.text, resp.utterances.iter().map(|u| u.text.as_str()).collect::<Vec<_>>().join(" "));
}

fn cfg_for(model: &vocaret::Model) -> vocaret::SessionConfig {
    let mut cfg = session_config(model);
    cfg.partials = false;
    cfg
}

#[test]
fn transcribe_reports_audio_dropped_under_drop_oldest() {
    let (engine, model) = engine_with_model("fake:delay=400:");
    let mut cfg = session_config(&model);
    cfg.partials = false;
    cfg.max_buffered_audio_ms = 1000;
    cfg.overrun_policy = OverrunPolicy::DropOldest;
    let session = engine.open_session(&cfg).expect("open");
    let mut audio = Vec::new();
    for _ in 0..10 {
        audio.extend(tone(2000));
        audio.extend(silence(1000));
    }
    let resp = session.transcribe(&TranscribeRequest::from_f32(audio, RATE)).expect("transcribe");
    eprintln!("dropped {} ms of {} ms, {} utterances", resp.dropped_ms, resp.audio_ms, resp.utterances.len());
    assert!(resp.dropped_ms > 0, "{resp:#?}");
    assert!(resp.dropped_ms < resp.audio_ms);
}
