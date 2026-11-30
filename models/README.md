# Models

The engine ships with **one** recommended speech model. The voice-activity
model is compiled into the library, so there is nothing else to download.

Machine-readable version of this page: [manifest.json](manifest.json).
Full benchmark: `bench/out/report.md`, which `python bench/report.py` writes
from a run of the scripts in `bench/` (the output is not in the repository).

## The model

| | |
|---|---|
| File | `ggml-parakeet-ultra-q6_k.bin` |
| Size | 572,575,719 bytes |
| SHA-256 | `493af766991ab61aed01eb363719566e3b633e5c92ff903282d2048242993be1` |
| What it is | Moondream **Parakeet Ultra** (a post-training of NVIDIA Parakeet TDT 0.6B v3), converted to the engine's ggml format and quantised to q6_k |
| Languages | 25 European languages; benchmarked here for English and German |
| Licence of the weights | CC-BY-4.0 (attribution required, commercial use allowed) |
| Runs on | CPU only. About 660 MB of memory while loaded |

Attribution to carry in your product's notices:

> Speech recognition uses Parakeet Ultra by Moondream
> (https://huggingface.co/moondream/parakeet-ultra), derived from
> Parakeet TDT 0.6B v3 by NVIDIA
> (https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3), both licensed
> CC-BY-4.0. The weights were converted to another file format and quantised.

### Getting the file into your artifact store

The exact file above is not hosted publicly; it is produced from public
inputs. Two ways:

1. **Upload the produced file.** It is in this folder after the steps below
   have been run once. Verify the SHA-256 after upload.
2. **Reproduce it** from the public inputs (all hashes verified on download):

   | Input | URL | Size | SHA-256 |
   |---|---|---|---|
   | Parakeet Ultra, F16 GGUF | https://huggingface.co/handy-computer/parakeet-ultra-gguf/resolve/main/parakeet-ultra-F16.gguf | 1,256,724,448 | `cd97f94fa50a034a9019a47e2ed7a2de3963eed8316d1df4de9efdccca6fe78d` |
   | Parakeet v3, F16 GGUF (mapping reference) | https://huggingface.co/handy-computer/parakeet-tdt-0.6b-v3-gguf/resolve/main/parakeet-tdt-0.6b-v3-F16.gguf | 1,255,869,856 | `d9ec7e2c39da7b4fec3e01e71e82c7f7bbe97741e08c0c054091bf3d520a41d3` |
   | Parakeet v3, ggml f16 (format template) | https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-f16.bin | 1,255,897,319 | `833bffc9513b2cae867ee9e51633cfd11e4d51aaa5597c8ac02159385a2b426f` |

   Then run the converter and the quantiser as described in
   [native/tools/convert/README.md](../native/tools/convert/README.md)
   (`parakeet_gguf_to_ggml.py convert ... --f32`, then
   `parakeet-quantize <f32 file> ggml-parakeet-ultra-q6_k.bin q6_k`). The
   converter proves itself first: the original v3 model converted the same
   way is byte-identical to the published v3 file.

### Measured (Intel i7-9700K, 8 cores, no GPU; through the engine)

Word error rate on 40 English and 40 German FLEURS clips, 20 clips that switch
language, and 36 synthetic German/English developer sentences (lower is
better; the simple scoring used here counts "40" against "forty" as an error,
so absolute numbers run higher than published leaderboards):

| | English | German | Language switch | Developer sentences, with vocabulary |
|---|---|---|---|---|
| **Parakeet Ultra q6_k** | 6.4% | 5.0% | 6.5% | 9.9% (86% of terms) |
| Whisper large-v3-turbo q8_0, for reference | 6.4% | 4.7% | 5.6% | 11.2% (77%) |

Speed and latency:

| | All 8 cores | 4 threads |
|---|---|---|
| Decode of a 10.7 s utterance | 0.50 s | 0.76 s |
| Final text after the speaker's pause is confirmed, mean (worst) | 0.04 s (0.27 s) | 0.13 s (0.59 s) |
| Whisper turbo, same measure | 2.5 s (8.5 s) | 5.9 s (13.3 s) |

Model load takes about 0.2 s. With a vocabulary set, the final decode searches
two candidates where a term could occur, which adds 15 to 33% to its decode
time (a 10-second utterance: about 0.60 s instead of 0.47 s on 8 cores).

The developer-sentence figure was measured after the vocabulary search was
added; `bench/out/report.md` predates it and shows 11.2% (80%) for that cell.

## A model you can download today

The recommended file has to be produced once (above). To try the engine
without that step, `npm run setup` (in this repository) and
`npx @vocaret/node install` (in a Node project) download the public model
Ultra was trained from, already in the engine's format:

| | |
|---|---|
| File | `ggml-parakeet-tdt-0.6b-v3-q4_k.bin` |
| URL | https://huggingface.co/ggml-org/parakeet-GGUF/resolve/main/ggml-parakeet-tdt-0.6b-v3-q4_k.bin |
| Size | 415,611,879 bytes |
| SHA-256 | `8b205b8b39c6535e153de6fb11c51db46125d45c4f16ba496fe41a0fe71b885e` |
| What it is | NVIDIA Parakeet TDT 0.6B v3, quantised to q4_k |
| Licence of the weights | CC-BY-4.0: credit NVIDIA (https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3) |

It loads as it is and runs at the same speed. In the tests here it makes
about one more error per hundred English words than Ultra (see "Tested and
not recommended" below), so use it to evaluate and Ultra to ship.

## Other files of the same model

Not kept in this folder; produce them with the same recipe (other quantiser
argument) if you have a reason. The engine accepts them.

| File | Size | SHA-256 | Trade-off |
|---|---|---|---|
| `ggml-parakeet-ultra-q8_0.bin` | 668,757,119 | `fa28ec8c6afd9893da9829ec9f2fa908a60bc0fbebd37fd60bbd2f0953076fb2` | German 4.6% instead of 5.0%; a third slower at 4 threads; 755 MB in memory |
| `ggml-parakeet-ultra-q5_k.bin` | 491,715,559 | `da99352e5fffe9d4b2ae1652d84bd8a9a3b52ff61dd6b289c34e78767843a957` | Slightly faster; a little worse with vocabulary |
| `ggml-parakeet-ultra-q4_k.bin` | 415,611,879 | `c463493169bd63c4de3787357f1c41f1cd51f83fb0b05a56bf64990fcc82f2f6` | Smallest; German 5.4% |

## Tested and not recommended

All measured on the same clips and machine.

| Model | Result | Why not |
|---|---|---|
| Parakeet TDT 0.6B v3 (the original) | English 7.4%, German 5.0% | Ultra is the same size and speed and more accurate |
| Whisper large-v3-turbo | English 6.4%, German 4.7% | Same accuracy class but 5 to 7 times slower; finals take seconds on CPU; 1 GB in memory |
| Whisper medium | English 6.6%, German 6.7% | As slow as turbo, less accurate on German |
| Whisper small | English 7.4%, German 12.3% | German too weak |
| Whisper base, tiny | German 23% and 35% | German unusable |
| German Whisper turbo fine-tune (primeline, via cstr) | German 5.8%, English 6.7% | No better than plain turbo here |
| NVIDIA Nemotron 3.5 streaming 0.6B | English 13.1%, German 10.8% | Twice the errors of Parakeet |
| NVIDIA Canary 1B v2 | English 6.4%, German 4.4% | Twice as slow; must be told the language in advance |
| NVIDIA Canary 180M flash | English 10.4%, German 5.9% | Fastest tested, but English too weak |
| Qwen3-ASR 1.7B | English 5.2%, German 3.7% | Most accurate tested, but takes about as long as the audio itself on CPU and 2.2 GB |
| Qwen3-ASR 0.6B | English 5.4%, German 6.1% | Four times slower than Parakeet, worse German |
| Parakeet Redux (compact variant) | more errors on samples | Fell back to a slow code path on this CPU |
| Parakeet v3 in ONNX Runtime, 8-bit | 11.0% against 6.1% on the same 8 clips | Accuracy loss; the full-precision ONNX model needs 2.5 GB |

Whisper models still load in the engine (the backend is chosen from the file),
but Parakeet is what the engine is tuned and measured for.
