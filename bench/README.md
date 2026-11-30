# Measuring accuracy

Scripts that run `vocaret-cli` over test audio and test sentences and score
the result. Use them to decide whether a change to the engine, a model or a
setting is an improvement. Results are written to `bench/out/` and the audio
to `bench/data/`; neither is in the repository. Recorded results and what they
led to are in [native/MEASUREMENTS.md](../native/MEASUREMENTS.md).

Everything runs on Python 3.10 or later. The scoring is standard library only;
building the audio sets needs `numpy`, `pyarrow`, `soundfile` and, for
recordings at another sample rate, `scipy`. The scripts use the CLI from a
build of `native/` (`native/build/vocaret-cli`), and the models in `models/`.

## What is measured

| question | set | how |
|---|---|---|
| Does it hear the words? | 300 FLEURS utterances per language (`en-large`, `de-large`), about 6,500 words each | WER with a 95% interval |
| Does it punctuate and capitalise? | the same sets | F1 for sentence ends, commas and capitals |
| What does a poor recording cost? | 100 of those utterances with fan noise, other people talking, a low level, a clipped input; noise with no speech | WER against the clean files, paired; text from the noise |
| Does it get technical terms? | 36 synthetic developer sentences (`mixed`), each with its vocabulary | WER and term recall |
| Does it work for real voices? | sentences you record (`voice-en`, `voice-de`): terms, names, commands, corrections | WER, term recall, commands reported |
| Does it take dictation for a command? | 974 dictated sentences, 418 ways of saying the commands (text, no audio) | counts per file, checked in CI |

The small sets `en`, `de` and `switch` (40, 40 and 20 files) compare models
quickly. They hold about 900 words each, so one word is 0.1 point of WER and
the 95% interval is about two points either way: too coarse to judge a change
to the engine.

## Build the audio sets

```sh
python bench/build_fleurs.py --fetch      # FLEURS test split, English and German: 1.1 GB, CC-BY-4.0
python bench/build_fleurs.py              # en, de, switch, en-large, de-large
python bench/build_noisy.py               # degraded copies of 100 files of each large set, and noise alone
python bench/build_mixed.py               # the synthetic developer sentences (needs Piper)
```

## Run and compare

```sh
python bench/run_bench.py --models ggml-parakeet-ultra-q6_k.bin --out bench/out/before.jsonl
# change the engine, rebuild
python bench/run_bench.py --models ggml-parakeet-ultra-q6_k.bin --out bench/out/after.jsonl
python bench/compare.py bench/out/before.jsonl bench/out/after.jsonl
python bench/report.py --accuracy bench/out/after.jsonl
```

`compare.py` pairs the files of the two runs and prints, per set, the
difference in WER with a 95% interval. A difference whose interval contains
zero is not evidence of a change. `--cells en_large,de_large` runs only those
sets; `run_bench.py --help` lists them all.

To see what a degraded recording costs, compare a set with its clean source in
the same run:

```sh
python bench/compare.py bench/out/after.jsonl --a-cell en_large --b-cell en_pink10
```

## Voice commands on text

Whether a sentence is dictation or a voice command is decided from the
recognised words, so it is measured on sentences, without audio:

```sh
python bench/run_commands.py --show 5     # counts, and five examples of each kind of mistake
python bench/run_commands.py --check      # what CI runs: fails when a count got worse
python bench/run_commands.py --update     # after an intended change: record the new counts
```

The sentences are in `native/tests/corpus/`: chat messages and instructions
that must stay dictation, and the ways people phrase each command. Add
sentences there when a mistake turns up in use. `vocaret-cli cleanup` runs the
same stage on any text:

```sh
echo "Looks good. Send it." | native/build/vocaret-cli cleanup --lang en
```

## Record real voices

Synthetic and read speech is easier than a person dictating at a laptop. To
measure that, record the 150 sentences of `bench/voice/prompts.txt` (100
English, 50 German; about fifteen minutes per speaker):

```sh
python bench/record.py                    # then open http://localhost:5190
python bench/build_voice.py               # recordings -> bench/data/voice-en, voice-de
python bench/run_bench.py --models ggml-parakeet-ultra-q6_k.bin --cells voice_en,voice_de
```

The recorder saves to `bench/data/voice-raw/<speaker>/` on the computer it runs
on and nowhere else. Record with the microphone and in the room the product
will be used in. With "Browser audio processing" switched off the microphone is
recorded as it is, into a second folder, so the browser's noise suppression and
automatic gain can be compared with the raw signal on the same sentences.

## Speed and memory

`run_speed.py` measures latency and real-time factor on a subset, `peak_mem.ps1`
the peak memory of one run. Run them on an otherwise idle machine, and on the
kind of machine the product ships on: timings from a desktop CPU say little
about a laptop on battery.
