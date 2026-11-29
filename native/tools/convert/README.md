# Parakeet GGUF -> ggml converter

`parakeet_gguf_to_ggml.py` turns a Parakeet TDT GGUF file (another ggml
runtime's format, e.g. `tcpp-parakeet-ultra-F16.gguf`) into the ggml format
that whisper.cpp's Parakeet code, and so `native/`, loads.

The tensor mapping is derived **by value**, not written by hand: from a pair
of files that hold the same model in both formats (our
`ggml-parakeet-tdt-0.6b-v3-f16.bin` and `tcpp-parakeet-tdt-0.6b-v3-F16.gguf`),
every tensor of ours must equal exactly one GGUF tensor bit for bit after a
reshape, an axis permutation or an LSTM gate reorder; otherwise the script
stops and lists what did not match. For v3 all 697 GGUF tensors map exactly
(691 reshapes, 6 LSTM gate reorders); the 24 BatchNorm `num_batches_tracked`
counters (training bookkeeping the runtime never reads) are not in the GGUF and
are kept from the template. Everything that is not a weight (hyperparameters,
mel filterbank, window, TDT durations, vocabulary) is copied from the template
after checking that the two GGUFs agree on tokenizer and frontend metadata.
Unmapped source tensors (Ultra's voice-activity head `vad.*`) are dropped and
listed.

```sh
PY=python                                      # needs numpy + gguf (pip install numpy gguf)
C=native/tools/convert/parakeet_gguf_to_ggml.py
# 1. derive the mapping (written to parakeet-tdt-v3-gguf-map.json, checked in)
$PY $C map models/ggml-parakeet-tdt-0.6b-v3-f16.bin models/tcpp-parakeet-tdt-0.6b-v3-F16.gguf \
    native/tools/convert/parakeet-tdt-v3-gguf-map.json
# 2. prove it: v3 from GGUF must be byte-identical to our v3 file
$PY $C convert models/ggml-parakeet-tdt-0.6b-v3-f16.bin models/tcpp-parakeet-tdt-0.6b-v3-F16.gguf \
    models/tcpp-parakeet-tdt-0.6b-v3-F16.gguf native/tools/convert/parakeet-tdt-v3-gguf-map.json /tmp/v3.bin
$PY $C compare models/ggml-parakeet-tdt-0.6b-v3-f16.bin /tmp/v3.bin     # "byte-identical: True"
# 3. Ultra (f16), and an f32 copy as the input for k-quants
$PY $C convert models/ggml-parakeet-tdt-0.6b-v3-f16.bin models/tcpp-parakeet-tdt-0.6b-v3-F16.gguf \
    models/tcpp-parakeet-ultra-F16.gguf native/tools/convert/parakeet-tdt-v3-gguf-map.json \
    models/ggml-parakeet-ultra-f16.bin
$PY $C convert ... models/tcpp-parakeet-ultra-F16.gguf ... /tmp/ultra-f32.bin --f32
```

Quantise with whisper.cpp's `parakeet-quantize` example (build it in a scratch
directory, e.g. `cmake -S native/third_party/whisper.cpp -B native/build-quant
-DWHISPER_BUILD_EXAMPLES=ON ...; cmake --build native/build-quant --target
parakeet-quantize`):

```sh
parakeet-quantize models/ggml-parakeet-ultra-f16.bin models/ggml-parakeet-ultra-q8_0.bin q8_0
parakeet-quantize /tmp/ultra-f32.bin models/ggml-parakeet-ultra-q6_k.bin q6_k   # also q5_k, q4_k
```

k-quants must be made from the f32 file: their 256-wide blocks do not fit the
predictor/joint tensors (rows of 640), which the tool then keeps in the input
type, and the loader expects those as f32 (an f16 input gives files that fail
to load with "wrong size"). The tool supports q8_0, q6_k, q5_k, q4_k, q5_0,
q5_1, q4_0, q4_1, q3_k, q2_k.

`ggml_tensor_types.py FILE.bin [substring]` lists the tensor types of a file.

Licences: the Parakeet TDT 0.6B v3 and Moondream Parakeet Ultra weights are
CC-BY-4.0 (attribution required, changes indicated).
