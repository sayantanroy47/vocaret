//! Link-dependent: cleanup stage, running transcript / joins, and the
//! mid-sentence endpoint, on the core's fake backend.
#![cfg(not(feature = "no-link"))]

mod common;

use common::*;
use parlance::{Cleanup, CleanupFlags, EndpointOpenSilence, Error, Event, Join, TranscribeRequest, Transcript};
use std::time::Duration;

fn finals_of(events: &[Event]) -> Vec<&Transcript> {
    events
        .iter()
        .filter_map(|e| match e {
            Event::Final(t) if !t.text.is_empty() => Some(t),
            _ => None,
        })
        .collect()
}

/// Speaks `ms` of tone then enough silence for the endpoint, finishes, and
/// returns every event up to Finished.
fn run(session: &parlance::Session, speech_ms: &[u32]) -> Vec<Event> {
    let mut events = Vec::new();
    for &ms in speech_ms {
        push_paced(session, &tone(ms), 100, Duration::from_millis(20), &mut events);
        push_paced(session, &silence(1600), 100, Duration::from_millis(5), &mut events);
    }
    session.finish().expect("finish");
    events.extend(collect_until(session, Duration::from_secs(30), is_finished));
    events
}

const FILLER_SCRIPT: &str = "fake:um I I think we should deploy it today.";

#[test]
fn cleanup_default_removes_fillers_and_repeats() {
    let (engine, model) = engine_with_model(FILLER_SCRIPT);
    let mut cfg = session_config(&model);
    cfg.word_details = true;
    assert_eq!(cfg.cleanup, Cleanup::Default);
    let session = engine.open_session(&cfg).expect("open");
    let events = run(&session, &[2000]);
    let finals = finals_of(&events);
    assert_eq!(finals.len(), 1, "{events:#?}");
    let f = finals[0];
    eprintln!("text={:?} verbatim={:?}", f.text, f.verbatim_text);
    assert!(f.verbatim_text.starts_with("um I I think"), "{f:#?}");
    assert!(!f.text.to_lowercase().split_whitespace().any(|w| w == "um"), "filler kept: {:?}", f.text);
    assert!(!f.text.contains("I I "), "repeat kept: {:?}", f.text);
    assert!(f.text.starts_with("I think we should deploy"), "{:?}", f.text);
    // Removed words stay in `words`, flagged.
    let removed: Vec<&str> = f.words.iter().filter(|w| w.removed).map(|w| w.text.as_str()).collect();
    assert!(removed.iter().any(|w| w.trim().eq_ignore_ascii_case("um")), "{:#?}", f.words);
    assert!(removed.len() >= 2, "um + one I: {removed:?}");
    assert!(f.words.iter().any(|w| !w.removed));
    // Partials: verbatim is never shorter than the cleaned text.
    for e in &events {
        if let Event::Partial(p) = e {
            assert!(p.verbatim_text.len() >= p.text.len(), "{p:#?}");
        }
    }
}

#[test]
fn cleanup_off_keeps_the_verbatim_text() {
    let (engine, model) = engine_with_model(FILLER_SCRIPT);
    let mut cfg = session_config(&model);
    cfg.word_details = true;
    cfg.cleanup = Cleanup::Off;
    let session = engine.open_session(&cfg).expect("open");
    let events = run(&session, &[2000]);
    let finals = finals_of(&events);
    assert_eq!(finals.len(), 1, "{events:#?}");
    let f = finals[0];
    assert_eq!(f.text, f.verbatim_text);
    assert!(f.text.starts_with("um I I think"), "{:?}", f.text);
    assert!(f.words.iter().all(|w| !w.removed), "{:#?}", f.words);
}

#[test]
fn cleanup_custom_fillers_only() {
    let (engine, model) = engine_with_model(FILLER_SCRIPT);
    let mut cfg = session_config(&model);
    cfg.cleanup = Cleanup::Custom(CleanupFlags::NONE.with_fillers(true));
    let session = engine.open_session(&cfg).expect("open");
    let events = run(&session, &[2000]);
    let f = finals_of(&events)[0].clone();
    assert!(!f.text.to_lowercase().starts_with("um"), "{:?}", f.text);
    assert!(f.text.contains("I I think"), "repeats are kept without REPEATS: {:?}", f.text);
}

#[test]
fn running_transcript_and_joins_across_utterances() {
    // period=1: every decoded window ends with a full stop, as Parakeet does.
    let (engine, model) = engine_with_model("fake:period=1:the quick brown fox jumps over the lazy dog");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let events = run(&session, &[1000, 1000]);
    let finals = finals_of(&events);
    assert_eq!(finals.len(), 2, "{events:#?}");
    eprintln!(
        "final 1: {:?} join {:?}; final 2: {:?} join {:?}; transcript {:?}",
        finals[0].text, finals[0].join, finals[1].text, finals[1].join, finals[1].transcript
    );
    assert_eq!(finals[0].join, Join::First);
    assert!(matches!(finals[1].join, Join::Sentence | Join::Continue), "{:?}", finals[1].join);
    assert_eq!(finals[0].transcript, finals[0].text);
    // The running transcript holds both utterances.
    let t = &finals[1].transcript;
    assert!(t.len() > finals[0].text.len() + finals[1].text.len() / 2, "{t:?}");
    assert!(t.to_lowercase().starts_with("the quick brown"), "{t:?}");
    assert!(
        t.trim_end().ends_with(finals[1].text.trim_end_matches('.').trim_end()) || t.ends_with(&finals[1].text),
        "{t:?}"
    );
    // Stable prefixes never retract within the take, and split safely.
    let mut last_stable = String::new();
    for e in &events {
        let (stable, full) = match e {
            Event::Partial(p) => (p.transcript_stable().to_owned(), p.transcript.clone()),
            Event::Final(f) if !f.text.is_empty() => (f.transcript_stable().to_owned(), f.transcript.clone()),
            _ => continue,
        };
        assert!(full.starts_with(&stable));
        assert!(stable.starts_with(&last_stable), "stable transcript retracted: {last_stable:?} -> {stable:?}");
        last_stable = stable;
    }
    // A partial of the second utterance already shows the first final in its transcript.
    let second_partial = events.iter().find_map(|e| match e {
        Event::Partial(p) if p.meta.utterance_id == finals[1].meta.utterance_id && !p.text.is_empty() => Some(p),
        _ => None,
    });
    if let Some(p) = second_partial {
        assert!(p.transcript.len() > p.text.len(), "{p:#?}");
    }

    // The one-shot path returns the same running transcript.
    let mut audio = tone(1000);
    audio.extend(silence(1600));
    audio.extend(tone(1000));
    audio.extend(silence(1600));
    let resp = session.transcribe(&TranscribeRequest::from_f32(audio, RATE)).expect("transcribe");
    assert_eq!(resp.utterances.len(), 2, "{resp:#?}");
    assert_eq!(resp.transcript, resp.utterances[1].transcript);
    assert!(resp.transcript.to_lowercase().starts_with("the quick brown"), "{resp:#?}");
}

#[test]
fn mid_sentence_pause_does_not_end_the_utterance() {
    // No sentence punctuation in the script, so the text never ends a
    // sentence: an 850 ms pause (> endpoint_silence 650, < open 1000+) keeps
    // the utterance open by default, and splits it with the open rule off.
    let script = "fake:we should move the session store to postgres and then update the hook in the composer";
    let audio = |out: &mut Vec<f32>| {
        out.extend(tone(1500));
        out.extend(silence(850));
        out.extend(tone(1500));
        out.extend(silence(2500));
    };
    let count_utterances = |open: EndpointOpenSilence| {
        let (engine, model) = engine_with_model(script);
        let mut cfg = session_config(&model);
        cfg.endpoint_silence_ms = 650;
        cfg.endpoint_open_silence = open;
        let session = engine.open_session(&cfg).expect("open");
        let mut a = Vec::new();
        audio(&mut a);
        let mut events = Vec::new();
        push_paced(&session, &a, 100, Duration::from_millis(30), &mut events);
        session.finish().expect("finish");
        events.extend(collect_until(&session, Duration::from_secs(30), is_finished));
        events.iter().filter(|e| matches!(e, Event::SpeechEnd { .. })).count()
    };
    assert_eq!(count_utterances(EndpointOpenSilence::Millis(3000)), 1, "open sentence kept the utterance");
    assert_eq!(count_utterances(EndpointOpenSilence::Off), 2, "with the rule off the pause ends it");
}

#[test]
fn endpoint_open_silence_limits() {
    let (engine, model) = engine_with_model("fake:");
    let open = |v: EndpointOpenSilence| {
        let mut cfg = session_config(&model);
        cfg.endpoint_silence_ms = 650;
        cfg.endpoint_open_silence = v;
        engine.open_session(&cfg).map(drop)
    };
    assert!(open(EndpointOpenSilence::Default).is_ok());
    assert!(open(EndpointOpenSilence::Off).is_ok());
    assert!(open(EndpointOpenSilence::Millis(650)).is_ok(), "lower limit = endpoint_silence_ms");
    assert!(open(EndpointOpenSilence::Millis(10_000)).is_ok(), "upper limit");
    assert!(matches!(open(EndpointOpenSilence::Millis(649)), Err(Error::InvalidConfig { .. })));
    assert!(matches!(open(EndpointOpenSilence::Millis(10_001)), Err(Error::InvalidConfig { .. })));
    assert!(matches!(open(EndpointOpenSilence::Millis(0)), Err(Error::InvalidRequest { .. })));
}

#[test]
fn cleanup_all_rules_accepted_by_the_core() {
    let (engine, model) = engine_with_model("fake:");
    for c in [Cleanup::Default, Cleanup::Off, Cleanup::Custom(CleanupFlags::ALL), Cleanup::Custom(CleanupFlags::NONE)] {
        let mut cfg = session_config(&model);
        cfg.cleanup = c;
        engine.open_session(&cfg).unwrap_or_else(|e| panic!("{c:?}: {e}"));
    }
}

/// A final with no text (here: a known hallucination line, rejected by the
/// guard) has `Join::None` and leaves the running transcript unchanged.
#[test]
fn rejected_final_has_join_none() {
    let (engine, model) = engine_with_model("fake:ms_per_word=300:Thanks for watching!");
    let session = engine.open_session(&session_config(&model)).expect("open");
    let mut a = tone(1200);
    a.extend(silence(1600));
    a.extend(tone(600)); // exactly the three-word boilerplate line
    a.extend(silence(1600));
    let mut events = Vec::new();
    push_paced(&session, &a, 100, Duration::from_millis(10), &mut events);
    session.finish().expect("finish");
    events.extend(collect_until(&session, Duration::from_secs(30), is_finished));
    let finals: Vec<&Transcript> = events
        .iter()
        .filter_map(|e| match e {
            Event::Final(t) => Some(t),
            _ => None,
        })
        .collect();
    assert_eq!(finals.len(), 2, "{events:#?}");
    assert_eq!(finals[0].join, Join::First);
    assert!(finals[1].text.is_empty(), "{:#?}", finals[1]);
    assert_eq!(finals[1].join, Join::None);
    assert_eq!(finals[1].transcript, finals[0].transcript, "an empty final does not change the transcript");
}

/// "Meet on Tuesday." <pause> "No, wait, on Wednesday.": the correction is its
/// own utterance, so its final replaces the previous one (`Join::Replace`).
#[test]
fn correction_in_its_own_utterance_replaces_the_previous_final() {
    for (cleanup, want_join, want) in [
        (Cleanup::Default, Join::Replace, "Meet on Wednesday."),
        (
            Cleanup::Custom(CleanupFlags::DEFAULT.with_self_correction(false)),
            Join::Sentence,
            "Meet on Tuesday. No, wait, on Wednesday.",
        ),
    ] {
        let (engine, model) = engine_with_model("fake:Meet on Tuesday. | No, wait, on Wednesday.");
        let mut cfg = session_config(&model);
        cfg.cleanup = cleanup;
        cfg.endpoint_open_silence = EndpointOpenSilence::Off;
        let session = engine.open_session(&cfg).expect("open");
        let events = run(&session, &[750, 1000]);
        let finals: Vec<&Transcript> = events
            .iter()
            .filter_map(|e| match e {
                Event::Final(t) => Some(t),
                _ => None,
            })
            .collect();
        assert_eq!(finals.len(), 2, "{cleanup:?}: {events:#?}");
        assert_eq!(finals[0].text, "Meet on Tuesday.");
        assert_eq!(finals[1].join, want_join, "{cleanup:?}: {:#?}", finals[1]);
        assert_eq!(finals[1].transcript, want, "{cleanup:?}");
        if want_join == Join::Replace {
            assert_eq!(finals[1].text, want, "the text is the corrected whole");
            assert_eq!(finals[0].transcript_stable(), "", "the last final stays open to correction");
        }
    }
}

/// A command spoken as the last sentence comes back as `command`, out of the
/// text; words a stage rewrote carry what was heard.
#[test]
fn commands_and_originals() {
    let (engine, model) =
        engine_with_model("fake:Move it to Redis, no wait, actually Postgres. Replace use state with use reducer. | unused");
    let mut cfg = session_config(&model);
    cfg.word_details = true;
    cfg.endpoint_open_silence = EndpointOpenSilence::Off;
    let session = engine.open_session(&cfg).expect("open");
    let events = run(&session, &[3600]);
    let f = events
        .iter()
        .find_map(|e| match e {
            Event::Final(t) if !t.text.is_empty() => Some(t),
            _ => None,
        })
        .unwrap_or_else(|| panic!("{events:#?}"));
    assert_eq!(f.text, "Move it to Postgres.");
    let cmd = f.command.as_ref().expect("command");
    assert_eq!(cmd.kind, parlance::CommandKind::Replace);
    assert_eq!((cmd.target.as_str(), cmd.replacement.as_str()), ("use state", "use reducer"));
    assert_eq!(cmd.said, "Replace use state with use reducer.");
    let postgres = f.words.iter().find(|w| w.text.starts_with("Postgres")).expect("word");
    assert_eq!(postgres.original.as_deref(), Some("Redis, no wait, actually Postgres"));

    // Off: the sentence is dictation.
    cfg.cleanup = Cleanup::Custom(CleanupFlags::DEFAULT.with_commands(false));
    let session = engine.open_session(&cfg).expect("open");
    let events = run(&session, &[3600]);
    assert!(events.iter().any(|e| matches!(e, Event::Final(t) if t.command.is_none() && t.text.ends_with("use reducer."))));
}

/// The transcript-stable contract against the real library: no byte that any
/// event reported as transcript-stable differs in a later event of the same
/// generation, and a PARTIAL's stable part never reaches into the utterance in
/// progress. Includes final-only cleanup (repeats), where the final rewrites
/// words the partials showed.
#[test]
fn transcript_stable_bytes_never_change_later() {
    for script in [
        "fake:um I I think we should deploy it today.",
        "fake:period=1:the quick brown fox jumps over the lazy dog",
        "fake:we we should move the store to postgres and and update the hook",
    ] {
        let (engine, model) = engine_with_model(script);
        let mut cfg = session_config(&model);
        cfg.endpoint_open_silence = EndpointOpenSilence::Off;
        let session = engine.open_session(&cfg).expect("open");
        let events = run(&session, &[1500, 1000, 2000]);
        let mut promised: Vec<(u64, String)> = Vec::new(); // (sequence, stable prefix)
        let mut finals_seen = 0;
        for e in &events {
            let (seq, transcript, stable, live_text) = match e {
                Event::Partial(p) => (p.meta.sequence, &p.transcript, p.transcript_stable(), Some(&p.text)),
                Event::Final(f) => (f.meta.sequence, &f.transcript, f.transcript_stable(), None),
                _ => continue,
            };
            for (s, earlier) in &promised {
                assert!(
                    transcript.starts_with(earlier.as_str()),
                    "{script}: event {seq} changed bytes promised stable by event {s}: {earlier:?} vs {transcript:?}"
                );
            }
            if let Some(text) = live_text {
                // The live utterance is entirely outside the stable part.
                assert!(stable.len() + text.len() <= transcript.len(), "{script}: {e:#?}");
                if finals_seen == 0 {
                    assert_eq!(stable, "", "{script}: nothing is finished yet: {e:#?}");
                }
            } else {
                finals_seen += 1;
            }
            promised.push((seq, stable.to_owned()));
        }
        assert!(finals_seen >= 2, "{script}: {events:#?}");
    }
}
