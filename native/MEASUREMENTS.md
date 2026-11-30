# Measurements

What was measured while the engine was built, with the method next to each
number. Everything here ran on one machine (Intel i7-9700K, 8 cores, no SMT,
Windows 11, MSVC Release, AVX2 build) through the engine and `vocaret-cli`,
so the numbers compare settings with each other; they are not a leaderboard.
The test sets: 40 English and 40 German FLEURS clips, 20 clips that switch
language ("switch"), and 36 synthetic German/English developer sentences
spoken by a text-to-speech voice, each with its own vocabulary ("mixed");
the first section adds larger sets.
WER is word error rate, lower is better. The summary of the recommended
model is in [models/README.md](../models/README.md); the behaviour these
numbers led to is described in [README.md](README.md).

Parakeet Ultra is the recommended model and comes first. The Whisper
sections are kept for comparison and for hosts that load a Whisper model.

## Larger sets, poor recordings, punctuation, voice commands

Engine 1.3.0, Ultra q6_k, default threads, `--cleanup off`, measured with the
scripts in `bench/` ([bench/README.md](../bench/README.md) has the commands);
the paragraphs marked *Since 1.3.0* measure the changes made after it on the
same files. The sets: 300 FLEURS utterances per language ("large"), copies of
100 of them degraded in five ways, noise alone, and 1,392 sentences of text
for the voice commands. Every WER has the 95% interval that resampling its
files gives.

**What a set can tell.**

| set | files | words | WER | 95% interval |
|---|---|---|---|---|
| en | 40 | 915 | 6.4 | 4.3 to 8.7 |
| de | 40 | 868 | 5.0 | 2.9 to 7.3 |
| switch | 20 | 882 | 6.5 | 4.5 to 8.3 |
| mixed, no vocabulary | 36 | 517 | 19.3 | 14.4 to 24.9 |
| mixed, vocabulary | 36 | 517 | 10.1 | 6.2 to 14.2 |
| en-large | 300 | 6654 | 5.8 | 4.9 to 6.8 |
| de-large | 300 | 6221 | 4.9 | 4.1 to 5.6 |

On the 40-file sets one word is 0.1 point and the interval is two points
either way, so differences such as 6.6 against 6.7 between the quantisations
below are not differences. The vocabulary gain on the mixed set (19.3 to 10.1)
is far outside its noise; 86.7% of the terms come out right against 44.6%
without the vocabulary. To judge a change to the engine, run the large sets
before and after and compare the runs file by file (`bench/compare.py`): the
paired interval on 100 files is about half a point to a point either way (the
table of poor recordings below). 28 of the 388 English word errors are a
number written as digits against the reference's words ("2" for "two"), about
0.4 point that is formatting, not hearing.

**Punctuation and capitals.** F1 over the words output and reference share:

| set | sentence ends | commas | capitals |
|---|---|---|---|
| en-large | 96.1 | 74.5 | 88.0 |
| de-large | 95.3 | 89.4 | 98.1 |

The English capital mismatches go both ways in equal number (55 words
capitalised only in the reference, 55 only in the output), mostly title case
of common nouns ("National Parks", "Yoga"); no systematic error. Noise and
clipping leave these numbers where they are (within three points).

**Poor recordings.** 100 files of each large set, WER and its difference to
the same 100 clean files (paired, 95% interval; `bench/build_noisy.py`):

| recording | en | difference | de | difference |
|---|---|---|---|---|
| clean | 4.6 | | 5.1 | |
| fan noise 20 dB under the speech | 4.8 | +0.3 (-0.2 to +0.8) | 5.6 | +0.5 (-0.1 to +1.1) |
| fan noise 10 dB under | 6.9 | +2.4 (+1.4 to +3.4) | 9.3 | +4.2 (+2.9 to +5.4) |
| six people talking, 10 dB under | 6.3 | +1.7 (+0.9 to +2.6) | 7.6 | +2.5 (+1.4 to +3.6) |
| clipped, loud samples 12 dB past full scale | 5.6 | +1.0 (+0.5 to +1.6) | 5.4 | +0.3 (-0.3 to +0.9) |
| 30 dB quieter | 76.2 | 73 of 100 files empty | 9.4 | +4.3 (+1.9 to +7.1) |

Moderate noise (20 dB) costs nothing measurable; heavy noise costs two to
four points; hard clipping about one. A low input level is the one condition
that fails outright, and it fails silently. The English FLEURS recordings are
quiet to begin with (loud samples around -46 dBFS in the files that came back
empty, -11 dBFS in the others; German around -15 dBFS). One utterance at
falling levels, loud samples in dBFS (16-bit and float input behave the same):

| level | built-in voice detection | `--vad off` |
|---|---|---|
| -43 (as recorded), -53 | whole sentence | whole sentence |
| -63 | second half only | whole sentence |
| -68 | nothing | whole sentence |
| -73 and below | nothing | nothing |

The recogniser reads speech 25 dB below the level at which the voice detector
stops seeing it, so the text is lost before it is ever decoded, and the host
gets no event that says why.

*Since 1.3.0* Silero gets the input raised by up to 24 dB (`VadGain`, see
[README.md](README.md)); the decoded audio is unchanged. The same files,
paired against 1.3.0:

| recording | en 1.3.0 | en now | difference | de 1.3.0 | de now | difference |
|---|---|---|---|---|---|---|
| clean (300 files) | 5.8 | 5.8 | 0.0 (-0.2 to +0.3) | 4.9 | 4.8 | 0.0 (-0.1 to +0.1) |
| 30 dB quieter | 76.2 | 17.8 | -58.3 (-66.6 to -50.0) | 9.4 | 5.8 | -3.7 (-6.3 to -1.4) |
| fan noise 10 dB under | 6.9 | 5.7 | -1.2 (-2.1 to -0.4) | 9.3 | 9.4 | +0.1 (-0.3 to +0.5) |
| six people talking | 6.3 | 6.0 | -0.3 (-1.1 to +0.4) | 7.6 | 7.5 | -0.1 (-0.6 to +0.3) |
| fan noise 20 dB under | 4.8 | 4.6 | -0.2 (-0.6 to +0.1) | 5.6 | 5.7 | +0.1 (-0.3 to +0.6) |
| clipped | 5.6 | 5.6 | 0.0 | 5.4 | 5.4 | 0.0 |

The quiet English files that came back empty now come back with text (2 of
100 still empty: their loud samples were near -76 dBFS after the 30 dB, below
where the recogniser itself reads anything). German at -30 dB is now within a
point of clean. Clean speech, clipped speech and the other noises are
unchanged. Noise alone (100 files per language, the length of the
recordings: fan noise, hiss, mains hum or keyboard clicks at -70 to -30 dBFS)
gives no text either way, 0 of 200 files.

**Voice commands, decided on text** (`bench/run_commands.py`, sentences in
`tests/corpus/`; the cleanup stage alone, so no recognition errors are
involved). Sentences that are dictation:

| sentences | lines | taken for a command | of those applied by a host | reformatted or altered |
|---|---|---|---|---|
| chat messages, en / de | 250 / 150 | 0 / 0 | 0 / 0 | 0 / 0 |
| short replies, en / de | 30 / 24 | 5 / 4 | 1 / 1 | 1 / 0 |
| instructions that use the commands' verbs, en / de | 200 / 120 | 43 / 29 | 11 / 0 | 3 / 0 |

Ordinary chat never triggers a command. Instructions to an assistant or a
colleague do, in a fifth of the cases, always as REPLACE or DELETE: "The
timeout is too short. Change the timeout to thirty seconds." is reported as
replacing "timeout" in the draft. A host applies such a command only when its
target is in the draft, which was the case within the same utterance for 11
of the 43 (the German count is a lower bound: the test looks for the exact
target words, "den Timeout", where a host matches loosely). Among the short
replies, "Never mind." and "Vergiss das." are taken for UNDO, and "Next line
of the log, please." loses its first two words to the line-break rule.

Commands as people phrase them, written without knowledge of the rules (14
English and 10 German phrasings for each of the 11 commands):

| | right | another command | dictated |
|---|---|---|---|
| en, 154 phrasings | 65 | 9 | 80 |
| de, 110 phrasings | 23 | 5 | 82 |

REPLACE and DELETE are understood in most phrasings (en 13 and 12 of 14).
The fixed-phrase commands are understood only close to the documented words:
new line 3 of 14, new paragraph 2, undo 3, send 5, clear 4. A polite or
slightly longer form fails ("New line please." is dictated as "Please.",
"Neue Zeile bitte." as "Bitte."; "Start a new line.", "Take that back.",
"Go ahead and send." and "Start over." are dictated whole). German has no
rule for deleting the last word or sentence (0 of 20), and "Mach das zu einer
nummerierten Liste." gives a bulleted list.

*Since 1.3.0* a `Replace` or `Delete` whose target starts with an article or
a pronoun, or has "in the ..." inside it, is dictated; questions are never
commands; "please" / "bitte" around a command are ignored; and the
phrasings below are understood (details in [INTEGRATION.md](../INTEGRATION.md#voice-commands)).
Two more sets were written afterwards by someone who saw neither the rules
nor the sets above: 120 English and 80 German instructions, and 88 English and
66 German phrasings told to avoid the usual forms ("New line.", "Send it.").

| sentences | 1.3.0 | now |
|---|---|---|
| chat messages, en / de (400) | 0 commands | 0 |
| short replies, en / de (54) | 9 | 2 ("Never mind.", "Vergiss das.": UNDO) |
| instructions, first set (320) | 72 | 5 |
| instructions, later set (200) | 35 | 0 |
| phrasings, first set (264): right / wrong command | 88 / 14 | 224 / 0 |
| phrasings, later set (154): right / wrong command | 6 / 3 | 80 / 0 |

The later phrasings scored 35 of 154 with the first round of rules; a second
round took patterns from them (other verbs for "delete the last word",
"here" after a command, German infinitives such as "Das letzte Wort
löschen."), so 80 is no longer a held-out figure. The five instructions
still taken for commands are sentences that are just as natural as commands
in a composer ("Start a new paragraph here.", "Mach das rückgängig bitte.",
"Mach eine Aufzählung daraus."); three of them occur among the phrasings as
well. What is still dictated: questions ("Can you start a new line?", about
half of the remaining misses), phrasings that an agent could take as an
instruction ("Start over.", "Go ahead and send.", "Use blue instead of
red."), and rarer forms ("Drop down a line.", "Fire it off.").

**Not measured yet.** Real voices at a laptop microphone: the sentences, a
recorder and the scoring are in `bench/` (`voice_en`, `voice_de`), no
recordings have been made. The playground captures the microphone with the
browser's echo cancellation, noise suppression and automatic gain on; whether
that helps or hurts recognition is unmeasured, and the recorder can record
both ways for that comparison. Timings on laptop CPUs.

## Parakeet Ultra

All through the engine and `vocaret-cli` on the i7-9700K (8 cores), idle
machine, Silero, unless stated. The tables below were measured at 4 threads;
the numbers of the released engine (Ultra q6_k,
default threads: en 6.4%, de 5.0%, switch 6.5%) are in `bench/out/report.md`,
which `python bench/report.py` writes (the output is not in the repository).

**Model.** Parakeet Ultra (Moondream's post-training of parakeet-tdt-0.6b-v3)
converted with `tools/convert` (v3 round trip: byte-identical file, 80/80
identical FLEURS transcripts) and quantised with `parakeet-quantize`. WER %,
batch, 4 threads, language pinned (switch: `en,de`; mixed: `en,de`, WER / term
recall); decode = one 10 s window at 4 threads (min of 3):

| model | size | en | de | switch | mixed, no vocab | mixed, vocab | 10 s decode |
|---|---|---|---|---|---|---|---|
| v3 q8_0 | 669 MB | 7.7 | 5.3 | 7.4 | 19.1 / 52% | 12.2 / 78% | 971 ms |
| v3 q4_k | 416 MB | 8.2 | 5.4 | 8.0 | 19.0 / 51% | 12.2 / 78% | |
| Ultra q8_0 | 669 MB | 6.7 | 4.8 | 6.6 | 19.3 / 45% | 11.4 / 78% | 983 ms |
| **Ultra q6_k (recommended)** | 573 MB | 6.7 | 5.0 | 6.8 | 19.3 / 45% | 11.2 / 80% | 704 ms |
| Ultra q5_k | 492 MB | 6.6 | 5.0 | 6.6 | 19.9 / 47% | 12.6 / 76% | 681 ms |
| Ultra q4_k | 416 MB | 6.7 | 5.4 | 6.8 | 19.1 / 49% | 12.4 / 76% | 633 ms |

Why ggml and not ONNX Runtime (measured on this CPU, same 8 clips): ORT fp32 0.053x real time at 4 threads and no gain at 8; our q6_k
0.074x at 4 threads and 0.052x at 8; ORT dynamic int8 was as fast but 11.0%
WER against 6.1%. With all cores ggml matches ORT fp32 at a quarter of the
memory.

**Threads (ggml patch).** One process, 10 s window: 4 threads 982 -> 984 ms,
8 threads 582 -> 579 ms (no change). Two processes x 8 threads on the 8
cores: before, every decode exceeded the CLI's 60 s limit; after, 1.4-2.8 s
per decode. The default `num_threads` is now min(physical cores, 8).

**Utterance context and transcript.** FLEURS / switch / mixed are almost
all single utterances: context 0 / 1500 / 3000 / 5000 ms gives en 6.7 for
all, de 4.8 / 5.0 / 4.8 / 4.8, switch 6.6 / 6.3 / 6.8 / 6.9, mixed 19.3 for
all (Ultra q8_0, cleanup off). On 40 clips with 0.8 s of silence inserted
inside a sentence (every clip splits there), 0 -> 3000 ms: WER en 10.2 ->
9.8, de 10.2 -> 8.6; spurious sentence breaks ("word. Word") in the
transcript: en 7 -> 0, de 13 -> 5 (6 real breaks in the references). Assigning
boundary words by start instead of midpoint lost first words (TDT times
shift ~100 ms in the joint decode; en 11.4) and was reverted. The fallback
without context never fired on the switch set.

**Punctuation reliability (endpoint input).** Decoded alone, FINALs end with
sentence punctuation at 80/80 real sentence ends, and at 7/20 (en) and 7/20
(de) mid-sentence 0.8 s pauses: "no full stop" reliably means mid-sentence,
"full stop" does not mean sentence end. Hence only the safe half below.

**Utterance starts.** Silero confirms an onset about 0.5 s late. Back-dating
used to apply to the first utterance of a stream only, so a later utterance
could lose its first words (three FLEURS clips separated by 1.6 s of digital
silence: the third FINAL read "the Egyptians..." instead of "Built by the
Egyptians..."), and with the energy VAD a quiet clip after a loud one was
blanked for about 5 s. Now every onset is back-dated for backends without
hallucination risk and the energy gate resets at each utterance end.
`test_parakeet` builds the same three-clip file and checks the first words
under both detectors. Sets before -> after (q6_k, cleanup off): en 6.7 -> 6.7,
de 4.8 -> 4.8, switch 6.9 -> 6.5, mixed 11.2 / 80% unchanged.

**Speculative final.** After 200 ms of silence the FINAL's window is decoded
in the background and partials stop; at the endpoint the result is adopted if
nothing changed (no speech since, no commit since, same vocabulary and
language state). FINAL latency after the endpoint, realtime, default threads,
q6_k, 18 clips with 1.5 s of silence appended (mean / max, ms):

| set | speculation off | speculation on | WER (both) |
|---|---|---|---|
| en (6 clips) | 798 / 1417 | 282 / 406 | 7.4% |
| de (6 clips) | 566 / 721 | 180 / 495 | 8.5% |
| mixed (6 clips) | 349 / 414 | 20 / 120 | 3.6% (terms 93%) |

A speculative final decoded before a pause commit must not be adopted after
it (it would repeat the committed text); `cut_commit` voids it and
`test_partials` covers the case.

**Endpoint while mid-sentence.** `endpoint_open_silence_ms` (default 1000):
the endpoint waits that long instead of 650 ms while the utterance's latest
decode does not end in ".", "?" or "!". 40 clips with 0.8 s of silence
inserted inside a sentence, realtime (off / 1000 / 1200 ms): clips split at
the pause en 20 / 9 / 8 of 20, de 20 / 11 / 10 of 20; WER en 9.8 / 8.0 / 8.0,
de 8.4 / 8.4 / 8.1. On the 18-clip realtime set WER is unchanged (7.4 / 8.5 /
3.6) and FINAL latency is not worse (en 241 -> 124 ms mean, de 80 -> 95,
mixed 0 -> 0; single runs).

**Vocabulary.** Term-start boost ratio (Ultra q8_0, cleanup off; mixed WER /
recall; 218 developer terms that never occur in FLEURS, en / de): none 6.7 /
4.7; 0.35 (default) 11.4 / 78%, 6.8 / 4.7; 0: 12.4 / 75%, 6.7 / -; 1
11.4 / 78%, 6.1 / 4.3; 3 11.0 / 77%, 6.7 / 5.3. None of the 218 terms (or
their words) occurs in the FLEURS references, so the better v200 numbers at
ratio 1 are not biasing but a side effect of boosting many common word starts
(at 3 German gets worse); with no gain on the mixed set the default stays
0.35.

**Vocabulary search.** Greedy TDT takes the best token at every
step, so a term whose first piece loses by a small margin is gone before the
fusion bonus of its continuation can count. With a vocabulary, COMMIT/FINAL
decodes now run a small beam in the vendored decoder (`VOCARET:` hunks):
hypotheses carry their own predictor state (LSTM h/c and prediction, copied
per hypothesis; the encoder output is shared) and are bucketed by the encoder
frame they read next, so only paths that consumed the same audio compete
(durations advance paths by different numbers of frames); identical histories
merge. A hypothesis widens beyond its best token only where a boosted token is
within 5 logits of it or a term match is in progress; elsewhere the step is
greedy. Scores are model log-probs (token + argmax duration) plus the fusion
bonus, and the bonus of a match in progress is refunded when the path leaves
the term before its end (no reward for false starts). Without a vocabulary the
greedy path runs unchanged; partials stay greedy (their cadence). Recommended
model q6_k, `--cleanup off`, default threads:

| mixed set, per-file vocabulary | WER | term recall |
|---|---|---|
| greedy + fusion (no correction) | 14.5% | 65% |
| beam 2 + fusion (no correction) | 12.0% | 76% |
| greedy + fusion + correction (before the search) | 11.2% | 80% |
| **beam 2 + fusion + correction (default)** | **9.9%** | **86%** |
| beam 3 + fusion + correction | 10.4% | 86% |
| beam 4 + fusion + correction | 10.8% | 87% |
| beam 2, widening margin 10 | 9.9% | 86% |
| beam 4, widening margin 10 | 11.2% | 87% |

Wider beams find more terms but delete more words (beam 4: 12 deletions
against 6), so 2 is the default. The 218 irrelevant terms on FLEURS, WER en /
de: no vocabulary 6.4 / 5.0, greedy 6.6 / 4.7, beam 2 6.2 / 4.6. Without a
vocabulary the transcripts are identical to greedy (en 40/40, de 40/40,
switch 20/20 files). On the four hard examples the search changes little:
"Dockerfile" and "useEffect" were already right at q6_k, "S3 Bocket" and
"useEffect" (without "Hook") stay, and synth-en-01's "roll out" became
"rolelt"; demo b.wav with "kubectl" stays "Quebec" in both (the audio's
"kub" piece is 6.8 logits behind and every continuation is a further 7-10
behind, more than the bonus). The gain is spread over the other files.
Decode overhead, one 10 s window (ms, min of 3): 4 threads: no vocabulary 766 ms (search off either way), 3 terms 769 -> 883 ms (+15%), 218 terms 767 -> 963 ms (+26%); 8 threads: no vocabulary 479 ms, 3 terms 474 -> 603 ms (+27%), 218 terms 485 -> 646 ms (+33%) (greedy -> beam 2; the encoder is unchanged, the per-token graphs run up to twice per step where the search widens).
Realtime, 6 mixed clips with 1.5 s of silence: greedy -> beam 2: WER 10.7% -> 8.3%, term recall 79% -> 93%, partial cadence 389 -> 396 ms (partials stay greedy), FINAL latency after the endpoint mean 0 -> 22 ms, max 0 -> 100 ms (the speculative final now runs the search).

**Cleanup.** Parakeet writes English fillers when they are spoken (Piper TTS
sentences, not natural hesitation: "um", "uh", "er", "Hmm", "MHM"); German TTS
fillers come out as "E", "Ö", "Öm", "eben", and Ultra wrote German "um" for
"öhm" (the reason German "um" is never removed). Numbers come out as digits
("25%", "$340", "2026", Ultra "21. Mai 2026"), so the number rule is opt-in.
`test_cleanup`: 79 English + 74 German table cases.

## Parakeet TDT 0.6B v3

Through the engine and `vocaret-cli` (`--threads 4`, Silero, as fast as
possible, no partials, one worker, idle machine). FLEURS en/de: 40 clips
each (413.6 s / 461.2 s); switch: 20 clips (an English and a German FLEURS
sentence with a pause); mixed: the 36 synthetic dev clips, per-file
`.vocab` for "vocab". WER, and term recall on mixed:

| model | en `en` | de `de` | en `en,de` | de `en,de` | switch `en,de` | mixed, no vocab | mixed, vocab | decode en / de (RTF) |
|---|---|---|---|---|---|---|---|---|
| parakeet-tdt-0.6b-v3-q8_0 | 7.7% | 5.3% | 7.7% | 5.3% | 7.4% | 19.1% / 52% | 12.2% / 78% | 37.9 / 40.8 s (0.09) |
| parakeet-tdt-0.6b-v3-q4_k | 8.2% | 5.4% | 8.2% | 5.4% | 8.0% | 19.0% / 51% | 12.2% / 78% | 26.2 / 27.6 s (0.06) |
| large-v3-turbo-q8_0 | 6.4% | 4.7% | 6.4% | 4.7% | 5.6% | 19.1% / 45% | 11.2% / 77% | 164.1 / 188.0 s (0.40) |
| small-q5_1 | 7.4% | 12.4% | 7.4% | 12.4% | 10.2% | 25.0% / 37% | 14.5% / 80% | 49.9 / 59.1 s (0.13) |

The whisper rows are the same as before the Parakeet backend was added
(turbo-q8_0 6.4 / 4.7 / 5.6, small-q5_1 7.4 / 12.4): branching on
capabilities changed nothing for whisper. For
Parakeet the allow-list does not change the decode (`en` and `en,de` give
identical text); labels with `en,de`, estimated from the text: every FINAL of the 40 + 40
FLEURS clips labelled correctly, switch 20/20 clips with both labels in the
spoken order (whisper: all correct too). With the first word lists one German utterance with
few function words ("Mehrere große Fernsehschirme wurden an verschiedenen
Orten in Rom aufgestellt.", fleurs-de-01917) kept the prior `en`; the
lists were extended (wurden, mehrere, ...; `in`/`an`/`also` now count for
both languages).
Decoding whole clips outside the engine gives 7.1% / 4.8% (q8_0); the engine
gives the same with `--vad off` (one window per clip: 7.1% / 4.8%). With Silero the
650 ms endpoint splits some clips at sentence-internal pauses and each piece
is decoded without the other's context: +0.6 / +0.5 points. That is the
price of an utterance per pause, as for whisper.

Vocabulary for Parakeet, chosen on these data (q8_0, mixed `en,de`; `B` =
the logit boost of the fusion, now `2 x vocabulary_boost`):

| setting | WER | term recall |
|---|---|---|
| no vocabulary | 19.1% | 52% |
| fusion only, B 2 / 4 / 6 | 18.4% / 14.9% / 15.3% | 55% / 66% / 69% |
| correction only (`vocabulary_boost < 0`) | 14.3% | 69% |
| fusion B 2 + correction | 13.2% | 75% |
| **fusion B 4 + correction (default, `vocabulary_boost` 0 = 2.0)** | **12.2%** | **78%** |
| fusion B 6 + correction | 13.0% | 80% |

(The B 2 / 6 and fusion-only rows were measured with the term-start boost
at 0.35 x B instead of 0.35 x `vocabulary_boost`; the default row was
re-measured with the shipped code, one word differs from its 0.35 x B run.)
The 218-term developer vocabulary that never occurs in the speech, on
FLEURS (all 40 + 40 clips, pinned), at the default: en 7.7% -> 7.8%, de
5.3% -> 5.3% (+1 word of 915; nothing in German). Neither stage alone gets
there: fusion cannot leave the acoustically likely segmentation
("Dockerfiler", "Held-Check" for Healthcheck, "Use-Effekt" for useEffect),
correction cannot invent a term the model did not approximately spell;
together q8_0 reaches turbo's recall with the prompt (77%) at a WER 1 point
higher, and below small-q5_1's.

Decode time for one window (encoder + greedy TDT, final only, VAD off,
min of 3 warm runs, English FLEURS speech; ms):

| threads | 5 s | 10 s |
|---|---|---|
| 1 | 1847 | 3842 |
| 2 | 955 | 1963 |
| 4 | 496 | 1016 |
| 8 | 311 | 611 |

The per-token graphs run with `min(threads, 2)` threads; on an idle machine
1, 2 or all threads cost the same within noise (8 threads: 313 / 311 / 386
ms for 1 / 2 / 8 decode threads on 5 s), so the default only avoids spinning
threads. Oversubscription is what hurts, and it hurts the encoder as much:
two processes x 8 threads on the 8 cores took 58-83 s for the 10 s window
(either decode-thread setting), against 0.6 s alone. Keep
`num_threads x max_parallel_decodes` at or below the idle cores.

Realtime (`--realtime`, partials on, `en,de`, Silero, one worker x 4
threads, no pause commits): the 6 English + 6 German clips of the
phrase-commit table and 6 mixed clips (synth-en/de-01..03, with their
`.vocab`). First PARTIAL = after SPEECH_START; cadence = mean gap between
PARTIALs of an utterance; latency = endpoint to FINAL; decode = all backend
time.

| finals / partials | set | WER | first PARTIAL mean (max) | cadence | FINAL latency mean (max) | decode |
|---|---|---|---|---|---|---|
| parakeet q8_0 alone | en | 9.5% | 137 ms (387) | 640 ms | 1.34 s (1.69) | 64.4 s |
| | de | 9.2% | 111 ms (357) | 722 ms | 1.01 s (1.47) | 54.9 s |
| | mixed | 3.6%, terms 93% | 244 ms (378) | 404 ms | 0.60 s (0.83) | 21.8 s |
| turbo-q8_0 / base | en | 6.9% | 249 ms (454) | 494 ms | 5.81 s (7.25) | 86.9 s |
| | de | 5.0% (1 label wrong) | 738 ms (2757) | 508 ms | 4.51 s (6.22) | 74.5 s |
| | mixed | 11.9%, terms 79% | 1204 ms (1765) | 552 ms | 2.62 s (3.39) | 30.8 s |
| small-q5_1 alone | en | 6.9% | 511 ms (542) | 1228 ms | 2.30 s (2.83) | 72.4 s |
| | de | 12.8% | 614 ms (1287) | 1176 ms | 1.95 s (3.46) | 63.9 s |
| | mixed | 25.0%, terms 100% | 724 ms (825) | 917 ms | 0.95 s (1.46) | 26.0 s |

Every FINAL equals the batch result of the same clip (batch on these 12
clips: parakeet 9.5% / 9.2%, turbo 6.9% / 5.0%, small 6.9% / 12.8%; this
sample is harder for Parakeet than the full sets). Parakeet gives the first
words 2-5x sooner than the alternatives and the FINAL about 4x sooner than
turbo (one 15 s window costs it ~1.5 s against turbo's 4-6 s) and in about
half to two thirds of small's time; on the full sets its WER is 0.6 (de) to
1.3 (en) points above turbo's and far below small's in German.

Pause commits (`--commit-pause 300`) on Parakeet, q8_0:

| | WER en / de | FINAL latency mean (max) en / de |
|---|---|---|
| batch, 40 + 40 clips, off (default) | 7.7% / 5.3% | |
| batch, commits 300 ms | 8.3% / 6.6% | |
| realtime, 12 clips, off (default) | 9.5% / 9.2% | 1.34 s (1.69) / 1.01 s (1.47) |
| realtime, commits 300 ms | 13.2% / 10.6% | 0.68 s (1.14) / 0.75 s (1.19) |

Not cheap: +0.6 / +1.3 points batch and +3.7 / +1.4 realtime (a phrase is
decoded without the audio before its cut, and Parakeet has no prompt to
carry the committed text), for 0.3-0.7 s of latency that is already low
without them. Recommendation: keep pause commits off for Parakeet too (the
default is unchanged).

Peak memory of `vocaret-cli` (one session, Silero, `en,de`, 4 threads,
fleurs-en-01936 at 4x speed with partials; Windows peak working set / peak
commit, and the engine's accounted model memory):

| model | peak working set | peak commit | accounted (model + 1 state) |
|---|---|---|---|
| parakeet q8_0 | 749 MiB | 1613 MiB | 1026 MiB |
| parakeet q4_k | 509 MiB | 1371 MiB | 784 MiB |
| large-v3-turbo-q8_0 | 1006 MiB | 1629 MiB | 1131 MiB |
| large-v3-turbo-q8_0 + base partial model | 1230 MiB | 2370 MiB | |
| small-q5_1 | 352 MiB | 955 MiB | 518 MiB |

Parakeet's encoder buffers are sized for its 50 s context but only the
window's part is touched, so its working set stays below the accounted
figure; commit exceeds the accounted figure by 440-590 MiB for every model
(ggml's per-graph work buffers, CRT heaps, Silero), not specific to Parakeet.

Guards on Parakeet output (q8_0, Silero, all of FLEURS en/de, switch and
mixed with vocabulary, 163 final decodes, debug log): no loop, echo or
crammed-tail cut and no rejection; `--no-guard` gives identical text for
every file. The words-per-second bound (2 + 6 words per second of VAD
speech) did reject real fast speech, fleurs-en-01936 played 1.5x fast (44
words in 8.4 s, 5.9 s of it voiced): empty FINAL. That bound targets
whisper continuing its prompt, so it now applies only to backends with a
prompt; the clip comes back whole (`test_parakeet` checks it). The
repetition cutter keeps one copy of a verbatim 8+-word repeat inside one
decode (jfk.wav twice, no pause: one copy) for both backends, by design.
Pitch-shifted 2x speech is not detected by Silero at all (no utterance);
with the energy VAD or none it is decoded.

## Whisper

### Elastic encoder context

i7-9700K (8 cores, no SMT), Windows 11, MSVC 19.40 Release, AVX2 baseline,
`num_threads = 8`, one decode worker. Decode times are the backend wall time
of one greedy final decode (`--no-partials --vad off --quality fast`), min of 5.

| window | model | full context (1500) | elastic | speedup |
|---|---|---|---|---|
| jfk.wav, 11.0 s | tiny | 288 ms | 172 ms (ctx 640) | 1.67x |
| jfk.wav, 11.0 s | base | 549 ms | 310 ms (ctx 640) | 1.77x |
| 3.4 s clip | tiny | 222 ms | 62 ms (ctx 256) | 3.6x |
| 3.4 s clip | base | 432 ms | 107 ms (ctx 256) | 4.0x |

Accuracy: on jfk.wav the elastic transcript equals full context word for word
for both models (only punctuation differs; checked in CI by `test_whisper`,
WER 0 vs elastic off and vs whisper's plain full-file decode). A manual sweep
over a.wav, b.wav and five 2-5 s clips cut from the three files showed
occasional single-word or casing differences in both directions (tiny: "Ask
not" -> "as not" on one clip; base: "Readys, no wait" vs "Readies, No Weight"
on a.wav; clips cut mid-word differ most), no systematic degradation, and no
hallucinations with the default floor/margin. Floor/margin sweep (min ctx /
margin): `256/64` (default) is the smallest setting without failures on both
models; `128/32` is fine on base but drifts on tiny's 2 s clips; margin `0`
makes tiny hallucinate (a trailing "Thank you." on jfk, a "No. No. No." loop
on a 2 s clip), so the margin after the audio matters more than the floor.

`--realtime` on jfk.wav (speech starts at ~0.3 s, `finish()` at 11.0 s):

| model | first PARTIAL | PARTIALs | FINAL after endpoint | decode total (incl. partials) |
|---|---|---|---|---|
| base | 527 ms (0.22 s after onset) | 24 | 313 ms | 7478 ms (rtf 0.68) |
| tiny | 448 ms | 25 | 273 ms | 5229 ms (rtf 0.48) |

The stable prefix grows from "And" (1.8 s) to "And so my fellow Americans ask
not what your country can do for you. ask what you can do for your" (10.3 s);
the FINAL equals whisper's plain full-file transcript. `push_audio` stays
under 1 ms with a 1.5 s decode in flight (`test_backpressure`).

### Decode time by window length

One greedy final decode (`--vad off --no-partials --no-commits --quality fast
--threads 8` - measured with 8 threads on an otherwise idle 8-core CPU; the
default is min(physical cores, 8), see `num_threads`; elastic context on), min of 3 after a warm-up, English FLEURS
speech cut to the window length (scratch clips from fleurs-en-01712/01864).
Milliseconds:

| model | 1 s | 3 s | 10 s | 25 s |
|---|---|---|---|---|
| tiny | 48 | 69 | 185 | 416 |
| base | 87 | 106 | 298 | 740 |
| small | 311 | 338 | 1653 | 2213 |
| small-q5_1 | 283 | 320 | 1402 | 1994 |
| medium-q5_0 | 862 | 967 | 2377 | 5995 |
| large-v3-turbo (f16) | 1538 | 1678 | 3765 | 9384 |
| large-v3-turbo-q8_0 | 959 | 2981* | 2470 | 6330 |
| large-v3-turbo-q5_0 | 1384 | 1408 | 3333 | 8353 |

Windows up to ~5 s cost the same (the encoder floor is 256 positions =
5.12 s). *On the 3 s clip q8_0's greedy decoder looped ("the sun darbinds"
plus repeats, cut afterwards by the repetition guard), so that cell is
decoder-bound. On this AVX2 CPU q8_0 is faster than q5_0 (cheaper
dequantisation); full-context turbo is 2.8-3.2x slower than elastic at equal
WER on FLEURS (en10 23.8% both before the VAD fix, de10 3.1% full vs 3.7%
elastic).

### Language choice

`--lang en,de --no-partials`, one session per file, so every German file
starts from the wrong prior (`initial_language` = en): the worst case for
the first implementation, which decoded in the prior and re-decoded after
detecting German.
As fast as possible, one worker x 8 threads; the current code with
`--no-commits` to isolate the language logic. FLEURS de: all 40 clips (461 s), turbo: every 4th
clip (10, 94 s). "lang" = first FINAL's language correct.

| model | first implementation, en,de: lang / WER / decode | current, en,de | current, pinned `de` |
|---|---|---|---|
| tiny | 37/40 / 39.6% / 25.1 s | 39/40 / 37.0% / 15.6 s | 34.7% / 12.4 s |
| base | 40/40 / 22.7% / 29.7 s | 40/40 / 23.2% / 20.6 s | 23.2% / 17.7 s |
| small-q5_1 | 40/40 / 13.5% / 73.7 s | 39/40 / 14.9% / 48.8 s | 13.0% / 39.9 s |
| turbo-q5_0 (10 clips) | 10/10 / 3.7% / 71.8 s | 10/10 / 3.7% / 59.7 s | 3.7% / 36.8 s |
| turbo-q5_0 + base partial model | - | 10/10 / 3.7% / 38.1 s | |

The language overhead on German over pinned drops from 1.8-2.1x to 1.2-1.3x
(tiny..small), 1.6x for turbo alone (its own pre-pass costs ~1.4 s) and 1.04x
when a base partial model runs the pre-pass. Pinned WER moved by +0.5 point
(base) between the two through the VAD gate change; the one German
clip the current code gets wrong with tiny and small (fleurs-de-01858) comes from
the same change: the utterance now includes trailing noise, whisper re-encodes
the tail, so only the 3 s pre-pass votes (before the VAD
change both were 40/40: tiny 35.3%, small 13.5%). English, same LID code
before the VAD change: decode +4 s (tiny, base) and +2 s (small) over 40
files for the pre-pass with a correct prior, WER unchanged (26.1 / 21.2 /
18.7%); turbo en10: 43.0 s vs 32.7 s pinned, with a base partial model 34.0
s. Sweeps before the encoder-pass fix gave tiny 36/40
(an English decision from re-encoded trailing silence); the
"one encoder pass" rule fixed it.

With partials (`--realtime`, the 12 clips of the phrase-commit table, en,de):

| model | first implementation, de / en: lang, WER, decode, FINAL latency | current, de / en |
|---|---|---|
| base | 5/6, 34.8%, 49.1 s, 553 ms / 6/6, 10.6%, 55.6 s, 443 ms | 5/6, 35.5%, 48.8 s, 605 ms / 6/6, 9.0%, 56.6 s, 487 ms |
| turbo-q5_0 | 5/6, 7.1%, 138.5 s, 13.8 s (max 56.6 s) / 6/6, 5.8%, 98.1 s, 5.7 s | 5/6, 7.8%, 83.2 s, 3.8 s (max 6.4 s) / 6/6, 6.9%, 87.0 s, 3.5 s |

With partials the language is decided by the first partial with >= 1.2 s of
speech in both versions, so base costs the same; turbo gains mostly from not
re-decoding long windows plus phrase commits (on by default for turbo at the time; opt-in now). The
German miss in all four runs is fleurs-de-01917's first utterance: turbo
transcribes it correctly in German but labels it `en` (hysteresis kept the
prior), base translates it.

tiny + Silero + `en,de` on fleurs-de-01677: the first implementation decided
en at 0.994 (elastic context; full context says de at 0.999) and whisper
dropped the English decode as no-speech, an empty FINAL. Now: `de`,
"Heute sind Lebeln und Eintagspliegen die einzigen Säkten ihre Fögen nicht
zurückplatten können." (test_whisper checks it, batch and realtime).

### Vocabulary biasing

bench/data/mixed: 36 SYNTHETIC clips (Piper TTS; the German voice speaks
English terms with German phonology, so treat this as a relative signal),
each with its own `.vocab`; `--lang en,de --no-partials --no-commits`.
WER / term recall (`bench/wer.py` `term_hits`):

| model | no vocabulary | prompt only (`boost < 0`) | boost 1 | boost 2 (default) | boost 3 | boost 5 |
|---|---|---|---|---|---|---|
| large-v3-turbo-q5_0 | 20.5% / 46% | 11.6% / 73% | 11.6% / 75% | 10.8% / 78% | 10.4% / 81% | 9.9% / 84% |
| small-q5_1 | 25.0% / 37% | 15.5% / 77% | 15.1% / 78% | 14.7% / 80% | 14.5% / 81% | 13.3% / 86% |

A 218-term developer vocabulary that never occurs in the speech, on FLEURS
(language pinned; small: 40 + 40 clips, turbo: 10 + 10), WER de / en:

| model | none | prompt only | boost 2 | boost 3 | boost 5 |
|---|---|---|---|---|---|
| small-q5_1 | 13.0% / 8.0% | 14.5% / 9.1% | 14.6% / 9.5% | 15.1% / 9.5% | 16.9% / 9.7% |
| large-v3-turbo-q5_0 | 3.7% / 11.7% | 2.6% / 11.7% | 2.6% / 11.2% | 3.1% / 11.2% | 3.1% / 11.2% |

The prompt does most of the work; the trie adds 3-5 points of recall at the
default and 9-11 at 5. An irrelevant glossary costs small 1-1.5 points through
the prompt, the trie adds
little at 2, 0.5 more at 3 and 2.3 more at 5 (German). The default stays 2.0:
3 buys 0.2-0.4 WER on the relevant set and costs as much on the irrelevant
one. "Pull Request" (synth-de-01): turbo writes "PullRick fest" without
vocabulary and with the prompt; with the trie the new hyphenated surface form
gives "Pull-Reck fest" from boost 2 on - the TTS voice says "Reck-fest" and
the acoustics win over the term's continuation even at 5. "reviewen" is not
in that clip's vocabulary (only "Pull Request", "Kubernetes", "Cluster"), so
no biasing applies; whisper writes "reviven" in every setting. The
start-of-term boost (0.35 x boost, `VOCARET_VOCAB_START_RATIO`) was not
changed.

### Phrase commits

`--realtime`, partials on, language pinned per set, 6 German + 6 English
FLEURS clips of 11-20 s (de 01836 01669 01769 01917 01939 01726, en 01847
01751 01936 02000 01864 01712; 89.6 s + 88.5 s), one worker x 8 threads.
Latency = endpoint (or `finish()`) to FINAL; decode = all backend time
(partials, commits, final, language pre-pass).

| finals | partials | commits | WER de / en | FINAL latency mean (max) de / en | decode total de / en |
|---|---|---|---|---|---|
| turbo-q5_0 | turbo-q5_0 | off | 7.1% / 5.8% | 6.1 s (9.3) / 6.1 s (8.6) | 90.8 s / 100.6 s |
| turbo-q5_0 | turbo-q5_0 | 300 ms / 2 s | 7.8% / 6.9% | 3.5 s (7.2) / 3.6 s (5.7) | 78.6 s / 89.7 s |
| turbo-q5_0 | small-q5_1 | off | 7.1% / 5.8% | 4.2 s (6.0) / 4.6 s (5.6) | 76.7 s / 87.0 s |
| turbo-q5_0 | small-q5_1 | 300 ms / 2 s | 7.8% / 6.9% | 3.1 s (6.6) / 3.1 s (6.1) | 70.5 s / 79.0 s |

`commit_min_speech_ms` 4000 (same set, before the last seam fixes) was worse
on latency (turbo: 5.5 s / 3.3 s mean, max 10.9 s) without a WER gain. This
12-clip sample understated the accuracy cost (see the full-set table under
"Phrase commits" in the README), so pause commits are opt-in. The WER cost is 1 word of 141 (de) and 2 of 189
(en) here. As fast as possible on all 80 FLEURS clips with base (pinned, no
partials, `--commit-pause 300` vs `--no-commits`): 24.1% vs 23.2% (de), 13.3%
vs 11.8% (en). With one worker, turbo finals and partials share the CPU: the first
PARTIAL comes after 2.1-4.2 s with turbo partials and after 1.2-2.4 s with
small-q5_1 partials.
