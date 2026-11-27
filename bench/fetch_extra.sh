#!/bin/bash
PY="B:/Github Projects/parlance/.tools/venv/Scripts/python.exe"
F="B:/Github Projects/parlance/bench/fetch.py"
M="B:/Github Projects/parlance/models"
"$PY" -I "$F" "$M/ggml-silero-v5.1.2.bin" "https://huggingface.co/ggml-org/whisper-vad/resolve/main/ggml-silero-v5.1.2.bin" 885098 29940d98d42b91fbd05ce489f3ecf7c72f0a42f027e4875919a28fb4c04ea2cf
"$PY" -I "$F" "$M/ggml-silero-v6.2.0.bin" "https://huggingface.co/ggml-org/whisper-vad/resolve/main/ggml-silero-v6.2.0.bin" 885098 2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987
"$PY" -I "$F" "$M/de-cstr-ggml-large-v3-turbo-german-f16.bin" "https://huggingface.co/cstr/whisper-large-v3-turbo-german-ggml/resolve/main/ggml-model.bin" 1624555275 6eb2e025198a6cbac7bdb1e86e278f5de002e583aae7bdfcf5183ef8da16decd
"$PY" -I "$F" "$M/de-cstr-ggml-large-v3-turbo-german-q5_0.bin" "https://huggingface.co/cstr/whisper-large-v3-turbo-german-ggml/resolve/main/ggml-model-q5_0.bin" 574041195 15e92e3db0993c52fffa781513eec9253475331c1be808f8fb409285c9d9d030
