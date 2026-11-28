//! Link-dependent: the runtime-agnostic `Stream`, async model loading and
//! async one-shot transcription, under a hand-rolled executor and under tokio
//! (a dev-dependency only: the library itself never creates a runtime).
#![cfg(not(feature = "no-link"))]

mod common;

use common::*;
use parlance::{Error, Event, ModelConfig, Stream, TranscribeRequest};
use std::pin::Pin;
use std::task::{Context, Poll};
use std::thread;
use std::time::Duration;

/// Feeds 2 s of speech then 1 s of silence from a plain thread, then finishes.
fn feed_in_background(session: parlance::Session) -> thread::JoinHandle<()> {
    thread::spawn(move || {
        let mut audio = tone(2000);
        audio.extend(silence(1000));
        for chunk in audio.chunks(ms_samples(100)) {
            while let Err(e) = session.push_audio(chunk) {
                assert!(e.is_overrun(), "{e}");
                thread::sleep(Duration::from_millis(5));
            }
            thread::sleep(Duration::from_millis(20));
        }
        session.finish().expect("finish");
    })
}

async fn collect_stream_until_finished(mut events: parlance::Events) -> Vec<Event> {
    let mut out = Vec::new();
    while let Some(ev) = events.next().await {
        let done = is_finished(&ev);
        out.push(ev);
        if done {
            break;
        }
    }
    out
}

#[test]
fn stream_under_hand_rolled_executor() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let events = session.events();
    let feeder = feed_in_background(session.clone());
    let got = block_on_timeout(Duration::from_secs(30), collect_stream_until_finished(events));
    feeder.join().expect("feeder");
    assert!(got.iter().any(|e| matches!(e, Event::SpeechStart { .. })), "{got:#?}");
    assert!(got.iter().any(|e| matches!(e, Event::Partial(_))), "{got:#?}");
    assert!(finals(&got).iter().any(|t| t.starts_with("the quick")), "{got:#?}");
    drop(engine);
}

#[test]
fn stream_wakes_for_an_event_that_arrives_while_pending() {
    // The stream is polled to Pending first, then audio arrives from another
    // thread; only the notify hook can wake it.
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut events = session.events();
    let fut = async move {
        let first = events.next().await;
        (first, events)
    };
    let s2 = session.clone();
    let pusher = thread::spawn(move || {
        thread::sleep(Duration::from_millis(300));
        s2.push_audio(&tone(1500)).expect("push");
    });
    let (first, _events) = block_on_timeout(Duration::from_secs(10), fut);
    assert!(matches!(first, Some(Event::SpeechStart { .. }) | Some(Event::Partial(_))), "{first:?}");
    pusher.join().expect("pusher");
    drop(engine);
}

#[test]
fn pending_stream_ends_when_engine_shuts_down() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut events = session.events();
    let waiter = thread::spawn(move || {
        block_on(async move {
            let first = events.next().await;
            let second = events.next().await;
            (first, second, events.ended_by().cloned())
        })
    });
    thread::sleep(Duration::from_millis(200));
    engine.shutdown();
    let (tx, rx) = std::sync::mpsc::channel();
    thread::spawn(move || tx.send(waiter.join()).ok());
    let (first, second, why) =
        rx.recv_timeout(Duration::from_secs(10)).expect("stream not woken by shutdown").expect("join");
    assert!(first.is_none(), "the stream ends quietly on shutdown: {first:?}");
    assert!(second.is_none());
    assert!(matches!(why, Some(Error::Shutdown { .. })), "{why:?}");
}

#[test]
fn stream_delivers_queued_final_after_engine_drop_then_ends() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut audio = tone(1500);
    audio.extend(silence(1000));
    session.push_audio(&audio).expect("push");
    session.finish().expect("finish");
    thread::sleep(Duration::from_millis(1500)); // decode completes, events queue up
    drop(engine);
    let mut events = session.events();
    let got = block_on_timeout(Duration::from_secs(20), async move {
        let mut got = Vec::new();
        while let Some(ev) = events.next().await {
            got.push(ev);
        }
        (got, events.ended_by().cloned())
    });
    assert!(finals(&got.0).iter().any(|t| t.starts_with("the quick")), "{got:#?}");
    assert!(matches!(got.1, Some(Error::Shutdown { .. })), "{got:#?}");
}

#[test]
fn stream_ends_on_close_from_another_thread() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let events = session.events();
    let s2 = session.clone();
    let closer = thread::spawn(move || {
        thread::sleep(Duration::from_millis(300));
        s2.close();
    });
    let (got, why) = block_on_timeout(Duration::from_secs(10), async move {
        let mut events = events;
        let mut n = 0usize;
        while events.next().await.is_some() {
            n += 1;
        }
        (n, events.ended_by().cloned())
    });
    closer.join().expect("closer");
    assert_eq!(got, 0);
    assert_eq!(why, Some(Error::Closed));
    drop(engine);
}

/// Review finding 5d: a waker running on the library's thread (inside the
/// notify hook) drops the last handle of the session it belongs to.
#[test]
fn waker_drops_last_session_handle_on_library_thread() {
    use std::sync::{Arc, Mutex};
    use std::task::Wake;

    // The waker owns the last `Session` handle (streams are weak and do not
    // keep the session open); waking it from the notify hook drops that
    // handle on the library's thread, inside the session's own hook.
    struct Owner {
        session: Mutex<Option<parlance::Session>>,
        dropped_on: Mutex<Option<thread::ThreadId>>,
        done: std::sync::mpsc::SyncSender<()>,
    }
    impl Wake for Owner {
        fn wake(self: Arc<Self>) {
            self.wake_by_ref();
        }
        fn wake_by_ref(self: &Arc<Self>) {
            let taken = self.session.lock().unwrap().take();
            if let Some(session) = taken {
                drop(session); // last handle: closes the session in its own hook
                *self.dropped_on.lock().unwrap() = Some(thread::current().id());
                let _ = self.done.try_send(());
            }
        }
    }

    let (engine, model) = engine_with_model("fake:delay=1000:");
    let mut cfg = session_config(&model);
    cfg.partials = false;
    cfg.vad_mode = parlance::VadMode::Off;
    let session = engine.open_session(&cfg).expect("open");
    let mut events = session.events();
    let (tx, rx) = std::sync::mpsc::sync_channel(1);
    let owner = Arc::new(Owner { session: Mutex::new(None), dropped_on: Mutex::new(None), done: tx });
    let waker = std::task::Waker::from(owner.clone());
    let mut cx = Context::from_waker(&waker);
    assert!(matches!(Pin::new(&mut events).poll_next(&mut cx), Poll::Pending));

    session.push_audio(&tone(1000)).expect("push");
    session.finish().expect("finish");
    *owner.session.lock().unwrap() = Some(session); // the waker now holds the only handle
    // An event queued before this line (SPEECH_START, on a fast ingest thread)
    // already ran the hook, when the waker had no session to drop yet, and
    // the hook only runs again once the queue has been emptied. Drain it, so
    // the next event (at the latest the FINAL) finds the waker armed.
    while let Poll::Ready(Some(_)) = Pin::new(&mut events).poll_next(&mut cx) {}
                                                    // The 1 s fake decode finishes on a worker, the FINAL is queued, the hook
                                                    // runs there and the waker drops the last handle.
    rx.recv_timeout(Duration::from_secs(20)).expect("waker never ran");
    let on = owner.dropped_on.lock().unwrap().expect("dropped");
    assert_ne!(on, thread::current().id(), "expected the library's thread");
    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(std::time::Instant::now() < deadline, "session not closed");
        thread::sleep(Duration::from_millis(10));
    }
    // The stream observes the close.
    assert!(matches!(Pin::new(&mut events).poll_next(&mut cx), Poll::Ready(None)));
    assert_eq!(events.ended_by(), Some(&Error::Closed));
    // The engine keeps working.
    let again = engine.open_session(&session_config(&model)).expect("reopen");
    again.push_audio(&tone(100)).expect("push");
}

/// Review F3: a render task holding `session.events()` must not keep the
/// session open after the host drops its `Session`.
#[test]
fn events_stream_does_not_keep_the_session_open() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut events = session.events();
    assert!(events.session().is_some());
    let render = thread::spawn(move || {
        block_on(async move {
            let mut n = 0usize;
            while events.next().await.is_some() {
                n += 1;
            }
            (n, events.ended_by().cloned(), events.session().is_none())
        })
    });
    thread::sleep(Duration::from_millis(300)); // the render task is parked in next()
    drop(session); // the host's last handle
    let (tx, rx) = std::sync::mpsc::channel();
    thread::spawn(move || tx.send(render.join()).ok());
    let (n, why, gone) = rx.recv_timeout(Duration::from_secs(10)).expect("stream did not end").expect("join");
    assert_eq!(n, 0);
    assert_eq!(why, Some(Error::Closed));
    assert!(gone);
    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    while engine.stats().expect("stats").sessions_open != 0 {
        assert!(std::time::Instant::now() < deadline, "session still open");
        thread::sleep(Duration::from_millis(10));
    }
    engine.unload_model(&model).expect("model no longer in use");
}

#[test]
fn transcribe_async_under_sustained_overrun() {
    // Decode-bound backlog: a 1 s input ring, slow fake decodes and a 30 s
    // request. The async path must park between events, not spin, and still
    // get every chunk in.
    let (engine, model) = engine_with_model("fake:delay=400:");
    let mut cfg = session_config(&model);
    cfg.max_buffered_audio_ms = 1000;
    cfg.partials = false;
    let session = engine.open_session(&cfg).expect("open");
    let mut audio = Vec::new();
    for _ in 0..10 {
        audio.extend(tone(2000));
        audio.extend(silence(1000));
    }
    let resp =
        block_on_timeout(Duration::from_secs(120), session.transcribe_async(TranscribeRequest::from_f32(audio, RATE)))
            .expect("transcribe_async");
    assert_eq!(resp.audio_ms, 30_000);
    assert!(resp.utterances.len() >= 5, "{resp:#?}");
    drop(engine);
}

#[test]
fn several_streams_on_one_session_share_events() {
    // Each event goes to exactly one stream; both get woken.
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let (tx, rx) = std::sync::mpsc::channel();
    for name in ["a", "b"] {
        let events = session.events();
        let tx = tx.clone();
        thread::spawn(move || {
            let got = block_on(collect_stream_until_finished(events));
            let _ = tx.send((name, got));
        });
    }
    feed_in_background(session.clone()).join().expect("feeder");
    let (first, mut all) = rx.recv_timeout(Duration::from_secs(30)).expect("no stream saw Finished");
    // The stream that got Finished has exited; a second finish cycle must
    // reach the other one.
    session.reset().expect("reset");
    session.finish().expect("finish");
    let (second, more) = rx.recv_timeout(Duration::from_secs(10)).expect("second stream never woken");
    assert_ne!(first, second);
    all.extend(more);
    assert!(finals(&all).iter().any(|t| t.starts_with("the quick")), "{all:#?}");
    drop(engine);
}

struct NoopWaker;
impl std::task::Wake for NoopWaker {
    fn wake(self: std::sync::Arc<Self>) {}
}

#[test]
fn dropping_a_stream_unregisters_it() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut events = session.events();
    // Poll once so it registers a waker, then drop it.
    let waker = std::task::Waker::from(std::sync::Arc::new(NoopWaker));
    let mut cx = Context::from_waker(&waker);
    assert!(matches!(Pin::new(&mut events).poll_next(&mut cx), Poll::Pending));
    drop(events);
    session.push_audio(&tone(500)).expect("push");
    drop(session);
    drop(engine);
}

#[test]
fn load_model_async_without_a_runtime() {
    let engine = engine();
    let model = block_on_timeout(Duration::from_secs(10), engine.load_model_async(ModelConfig::new("m", "fake:")))
        .expect("async load");
    assert_eq!(model.id(), "m");
    assert_eq!(engine.stats().expect("stats").models_loaded, 1);

    let dup = block_on_timeout(Duration::from_secs(10), engine.load_model_async(ModelConfig::new("m", "fake:")));
    assert!(matches!(dup, Err(Error::ModelExists { .. })), "{dup:?}");

    let missing =
        block_on_timeout(Duration::from_secs(10), engine.load_model_async(ModelConfig::new("x", "no/such/model.bin")));
    assert!(matches!(missing, Err(Error::ModelNotFound { .. })), "{missing:?}");

    let bad = block_on(engine.load_model_async(ModelConfig::new("nul\0", "fake:")));
    assert!(matches!(bad, Err(Error::InteriorNul { .. })));

    // Dropping the future does not cancel the load nor leak/crash.
    drop(engine.load_model_async(ModelConfig::new("dropped", "fake:")));
    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    while engine.model_info("dropped").is_err() {
        assert!(std::time::Instant::now() < deadline, "dropped load never completed");
        thread::sleep(Duration::from_millis(10));
    }

    // A load in flight when the engine is destroyed settles with SHUTDOWN (or
    // completes first); either way the future resolves.
    let pending = engine.load_model_async(ModelConfig::new("late", "fake:"));
    engine.shutdown();
    let late = block_on_timeout(Duration::from_secs(10), pending);
    assert!(late.is_ok() || matches!(late, Err(Error::Shutdown { .. })), "{late:?}");
    let after = block_on(engine.load_model_async(ModelConfig::new("after", "fake:")));
    assert!(matches!(after, Err(Error::Shutdown { .. })), "{after:?}");
}

#[test]
fn transcribe_async_without_a_runtime() {
    let (engine, model) = engine_with_model("fake:");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut audio = tone(2000);
    audio.extend(silence(800));
    let resp =
        block_on_timeout(Duration::from_secs(30), session.transcribe_async(TranscribeRequest::from_f32(audio, RATE)))
            .expect("transcribe_async");
    assert!(resp.text.starts_with("the quick"), "{resp:?}");
    assert_eq!(resp.audio_ms, 2800);
    drop(engine);
}

// ---------------------------------------------------------------------------
// tokio: the host's own runtime drives everything; the library creates none.
// ---------------------------------------------------------------------------

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn tokio_multi_thread_end_to_end() {
    let engine = engine();
    let model = engine.load_model_async(ModelConfig::new("fake", "fake:")).await.expect("async load");
    let session = engine.open_session(&session_config(&model)).expect("open");

    let producer = {
        let session = session.clone();
        tokio::spawn(async move {
            let mut audio = tone(2000);
            audio.extend(silence(1000));
            for chunk in audio.chunks(ms_samples(100)) {
                while let Err(e) = session.push_audio(chunk) {
                    assert!(e.is_overrun(), "{e}");
                    tokio::time::sleep(Duration::from_millis(5)).await;
                }
                tokio::time::sleep(Duration::from_millis(20)).await;
            }
            session.finish().expect("finish");
        })
    };
    let consumer = tokio::spawn(collect_stream_until_finished(session.events()));
    producer.await.expect("producer task");
    let events = tokio::time::timeout(Duration::from_secs(30), consumer).await.expect("timeout").expect("consumer");
    assert!(finals(&events).iter().any(|t| t.starts_with("the quick")), "{events:#?}");

    let resp = session
        .transcribe_async(TranscribeRequest::from_f32(tone(1500), RATE))
        .await
        .expect("transcribe_async in tokio");
    assert!(resp.text.starts_with("the quick"), "{resp:?}");

    // Destroy is bounded-blocking: do it off the async workers.
    tokio::task::spawn_blocking(move || engine.shutdown()).await.expect("shutdown");
}

#[tokio::test(flavor = "current_thread")]
async fn tokio_current_thread_is_woken_from_library_threads() {
    // On a current-thread runtime nothing else can poll the stream: progress
    // depends entirely on the notify hook waking the task from a library thread.
    let engine = engine();
    let model = engine.load_model_async(ModelConfig::new("fake", "fake:")).await.expect("async load");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let events = session.events();
    let mut audio = tone(2000);
    audio.extend(silence(1000));
    for chunk in audio.chunks(ms_samples(250)) {
        session.push_audio(chunk).expect("push");
    }
    session.finish().expect("finish");
    let got = tokio::time::timeout(Duration::from_secs(30), collect_stream_until_finished(events))
        .await
        .expect("stream stalled: lost wake-up");
    assert!(finals(&got).iter().any(|t| t.starts_with("the quick")), "{got:#?}");
    drop(session);
    drop(engine); // bounded-blocking destroy; acceptable at the end of a test
}
