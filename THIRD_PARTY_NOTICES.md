# Third-party notices

Parlance itself is licensed under the Apache License 2.0 ([LICENSE](LICENSE)).

The **npm packages** (`@parlance/mic-button`, `@parlance/composer`) have no
runtime dependencies and contain no third-party code.

The **native library** (`libparlance`, and anything that links it: the Rust
crates, `parlance-cli`) is statically linked with the components below. If you
distribute a binary that contains the library, ship this file with it.
`cmake --install` copies it to `share/licenses/parlance/`.

| Component | Version | Licence | Copyright |
|---|---|---|---|
| [whisper.cpp](https://github.com/ggml-org/whisper.cpp), including [ggml](https://github.com/ggml-org/ggml) | commit `96ec4d9823e9d0211944172da35f9f29134af990` (v1.9.6), fetched at build time | MIT | Copyright (c) 2023-2026 The ggml authors |
| Parakeet TDT runtime, vendored from whisper.cpp into `native/third_party_src/parakeet/` with changes marked `PARLANCE:` | v1.9.6 | MIT | Copyright (c) 2023-2026 The ggml authors |
| ggml thread-pool patch from [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp), `native/patches/ggml/` | — | MIT | Copyright (c) 2026 The transcribe.cpp authors |
| [Silero VAD](https://github.com/snakers4/silero-vad) voice-activity model, ggml conversion, compiled into the library from `native/assets/` | v6.2.0 | MIT | Copyright (c) 2020-present Silero Team |

## MIT License

The MIT-licensed components above are each provided under these terms, with
the copyright line given in the table:

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

## Speech model weights (not part of this repository or of any package)

No speech model is distributed with Parlance. The engine loads a model file
that you obtain separately; [models/README.md](models/README.md) names the
recommended one and how to produce it. Model weights carry their own licence.
The recommended model is CC-BY-4.0, which requires attribution in your
product's notices:

> Speech recognition uses Parakeet Ultra by Moondream
> (https://huggingface.co/moondream/parakeet-ultra), derived from
> Parakeet TDT 0.6B v3 by NVIDIA
> (https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3), both licensed
> CC-BY-4.0. The weights were converted to another file format and quantised.
