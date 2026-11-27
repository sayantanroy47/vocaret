//! Shared helpers for the link-dependent integration tests. They drive the
//! native core's built-in fake backend: a model path `fake:<script>` needs no
//! file; a decode of N ms of audio yields ceil(N/250) script words (from the utterance start), and
//! `fake:delay=<ms>:<script>` adds simulated decode time. A 220 Hz tone counts
//! as speech for the energy VAD, digital silence as silence.
#![allow(dead_code)]

use parlance::{Engine, EngineConfig, Event, Model, ModelConfig, Session, SessionConfig, VadMode};
use std::future::Future;
use std::pin::pin;
use std::sync::Arc;
use std::task::{Context, Poll, Wake, Waker};
use std::thread::{self, Thread};
use std::time::{Duration, Instant};

pub const RATE: u32 = 16_000;
pub const SCRIPT: &str = "the quick brown fox jumps over the lazy dog";

pub fn engine() -> Engine {
    let mut cfg = EngineConfig::default();
    cfg.num_threads = 1;
    cfg.max_parallel_decodes = 2;
    Engine::new(cfg).expect("engine")
}

pub fn engine_with_model(path: &str) -> (Engine, Model) {
    let engine = engine();
    let model = engine.load_model(&ModelConfig::new("fake", path)).expect("load fake model");
    (engine, model)
}

pub fn session_config(model: &Model) -> SessionConfig {
    let mut cfg = SessionConfig::new(model.id());
    cfg.input_sample_rate = RATE;
    cfg.vad_mode = VadMode::Energy;
    cfg.partial_interval_ms = 100;
    cfg
}

pub fn tone(ms: u32) -> Vec<f32> {
    let n = (RATE as usize * ms as usize) / 1000;
    (0..n).map(|i| 0.5 * (2.0 * std::f32::consts::PI * 220.0 * i as f32 / RATE as f32).sin()).collect()
}

pub fn silence(ms: u32) -> Vec<f32> {
    vec![0.0; (RATE as usize * ms as usize) / 1000]
}

pub fn ms_samples(ms: u32) -> usize {
    (RATE as usize * ms as usize) / 1000
}

/// Pushes in `chunk_ms` chunks, sleeping `pace` between chunks, backing off on
/// overrun, and draining ready events into `out`.
pub fn push_paced(session: &Session, samples: &[f32], chunk_ms: u32, pace: Duration, out: &mut Vec<Event>) {
    for chunk in samples.chunks(ms_samples(chunk_ms).max(1)) {
        let deadline = Instant::now() + Duration::from_secs(20);
        loop {
            match session.push_audio(chunk) {
                Ok(()) => break,
                Err(e) if e.is_overrun() => {
                    assert!(Instant::now() < deadline, "stuck in overrun back-off");
                    if let Some(ev) = session.next_event(Some(Duration::from_millis(10))).expect("poll") {
                        out.push(ev);
                    }
                }
                Err(e) => panic!("push_audio failed: {e}"),
            }
        }
        while let Some(ev) = session.try_next_event().expect("poll") {
            out.push(ev);
        }
        if !pace.is_zero() {
            thread::sleep(pace);
        }
    }
}

/// Collects events until `stop` matches (inclusive) or the timeout expires.
pub fn collect_until(session: &Session, timeout: Duration, mut stop: impl FnMut(&Event) -> bool) -> Vec<Event> {
    let deadline = Instant::now() + timeout;
    let mut out = Vec::new();
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        assert!(!left.is_zero(), "timed out after {timeout:?}; got {out:#?}");
        if let Some(ev) = session.next_event(Some(left)).expect("poll") {
            let done = stop(&ev);
            out.push(ev);
            if done {
                return out;
            }
        }
    }
}

pub fn is_finished(e: &Event) -> bool {
    matches!(e, Event::Finished { .. })
}

pub fn finals(events: &[Event]) -> Vec<String> {
    events
        .iter()
        .filter_map(|e| match e {
            Event::Final(t) => Some(t.text.clone()),
            _ => None,
        })
        .collect()
}

/// A minimal single-future executor: parks the thread until woken. Proves the
/// stream needs no runtime at all.
pub fn block_on<F: Future>(fut: F) -> F::Output {
    struct ThreadWaker(Thread);
    impl Wake for ThreadWaker {
        fn wake(self: Arc<Self>) {
            self.0.unpark();
        }
        fn wake_by_ref(self: &Arc<Self>) {
            self.0.unpark();
        }
    }
    let waker = Waker::from(Arc::new(ThreadWaker(thread::current())));
    let mut cx = Context::from_waker(&waker);
    let mut fut = pin!(fut);
    loop {
        match fut.as_mut().poll(&mut cx) {
            Poll::Ready(v) => return v,
            Poll::Pending => thread::park(),
        }
    }
}

/// `block_on` with a deadline; panics instead of hanging forever.
pub fn block_on_timeout<F: Future + Send + 'static>(timeout: Duration, fut: F) -> F::Output
where
    F::Output: Send + 'static,
{
    let (tx, rx) = std::sync::mpsc::channel();
    thread::spawn(move || {
        let _ = tx.send(block_on(fut));
    });
    rx.recv_timeout(timeout).expect("future did not complete in time (lost wake-up?)")
}
