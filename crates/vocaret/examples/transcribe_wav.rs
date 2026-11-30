//! Streams a 16-bit PCM WAV file through a session and prints partials and
//! finals as they arrive.
//!
//!     cargo run --example transcribe_wav -- <file.wav> [model-path]
//!
//! `model-path` defaults to `fake:` (the core's built-in fake backend), so the
//! example runs without model weights; pass a ggml model file for real output.
//! Multi-channel files are downmixed to mono. `VOCARET_NUM_THREADS` sets the
//! compute threads per decode.

use vocaret::{Engine, EngineConfig, Event, ModelConfig, SessionConfig};
use std::time::Duration;

struct Wav {
    sample_rate: u32,
    samples: Vec<i16>,
}

/// Minimal RIFF/WAVE reader: PCM format 1 (or WAVE_FORMAT_EXTENSIBLE), 16-bit.
fn read_wav(bytes: &[u8]) -> Result<Wav, String> {
    let u16_at = |b: &[u8], i: usize| b.get(i..i + 2).map(|s| u16::from_le_bytes([s[0], s[1]]));
    let u32_at = |b: &[u8], i: usize| b.get(i..i + 4).map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]));
    if bytes.get(0..4) != Some(b"RIFF") || bytes.get(8..12) != Some(b"WAVE") {
        return Err("not a RIFF/WAVE file".into());
    }
    let mut pos = 12;
    let mut fmt: Option<(u16, u16, u32, u16)> = None;
    while pos + 8 <= bytes.len() {
        let id = &bytes[pos..pos + 4];
        let len = u32_at(bytes, pos + 4).ok_or("truncated chunk header")? as usize;
        let body = bytes.get(pos + 8..(pos + 8 + len).min(bytes.len())).ok_or("truncated chunk")?;
        match id {
            b"fmt " => {
                fmt = Some((
                    u16_at(body, 0).ok_or("short fmt")?,
                    u16_at(body, 2).ok_or("short fmt")?,
                    u32_at(body, 4).ok_or("short fmt")?,
                    u16_at(body, 14).ok_or("short fmt")?,
                ));
            }
            b"data" => {
                let (format, channels, sample_rate, bits) = fmt.ok_or("data chunk before fmt chunk")?;
                if !(format == 1 || format == 0xFFFE) || bits != 16 {
                    return Err(format!("unsupported WAV: format {format}, {bits} bits (need 16-bit PCM)"));
                }
                let channels = usize::from(channels.max(1));
                let frames: Vec<i16> = body
                    .chunks_exact(2 * channels)
                    .map(|frame| {
                        let sum: i32 = frame.chunks_exact(2).map(|s| i32::from(i16::from_le_bytes([s[0], s[1]]))).sum();
                        (sum / channels as i32) as i16
                    })
                    .collect();
                return Ok(Wav { sample_rate, samples: frames });
            }
            _ => {}
        }
        pos += 8 + len + (len & 1);
    }
    Err("no data chunk".into())
}

fn print_event(event: &Event) -> bool {
    match event {
        Event::SpeechStart { audio_start_ms, .. } => eprintln!("[speech @ {audio_start_ms} ms]"),
        Event::Partial(p) => eprintln!("  ~ {}\x1b[2m{}\x1b[0m", p.stable(), p.unstable()),
        Event::Final(t) if t.text.is_empty() => eprintln!("  (rejected utterance)"),
        Event::Final(t) => println!(
            "{} [{}-{} ms, {}, conf {:.2}, decode {} ms]",
            t.text, t.audio_start_ms, t.audio_end_ms, t.language, t.confidence, t.decode_ms
        ),
        Event::Overrun { dropped_ms, .. } => eprintln!("[overrun: dropped {dropped_ms} ms]"),
        Event::Error(e) => eprintln!("[error: {}]", e.error),
        Event::Finished { .. } => return true,
        _ => {}
    }
    false
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let path = args.next().ok_or("usage: transcribe_wav <file.wav> [model-path]")?;
    let model_path = args.next().unwrap_or_else(|| "fake:".to_owned());
    let wav = read_wav(&std::fs::read(&path)?)?;
    eprintln!("{path}: {} samples at {} Hz", wav.samples.len(), wav.sample_rate);

    let mut engine_config = EngineConfig::default();
    // Compute threads per decode (0 = the physical cores, at most 8). Lower it when
    // the machine is shared: ggml's threads spin, so oversubscription is slow.
    if let Some(n) = std::env::var("VOCARET_NUM_THREADS").ok().and_then(|v| v.parse().ok()) {
        engine_config.num_threads = n;
    }
    let engine = Engine::new(engine_config)?;
    let model = engine.load_model(&ModelConfig::new("model", model_path))?;
    let mut config = SessionConfig::new(model.id());
    config.input_sample_rate = wav.sample_rate;
    config.word_details = true;
    let session = engine.open_session(&config)?;

    // Feed in 100 ms chunks (as a microphone would), draining events as we go.
    let step = (wav.sample_rate / 10).max(1) as usize;
    for chunk in wav.samples.chunks(step) {
        loop {
            match session.push_audio_i16(chunk) {
                Ok(()) => break,
                Err(e) if e.is_overrun() => {
                    // Back off: wait briefly for the core to catch up.
                    if let Some(ev) = session.next_event(Some(Duration::from_millis(20)))? {
                        print_event(&ev);
                    }
                }
                Err(e) => return Err(e.into()),
            }
        }
        while let Some(ev) = session.try_next_event()? {
            print_event(&ev);
        }
    }
    session.finish()?;
    for ev in session.blocking_events() {
        if print_event(&ev) {
            break;
        }
    }
    Ok(())
}
