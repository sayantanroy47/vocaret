# vocaret-sys

Raw FFI bindings to the Vocaret native streaming speech-to-text core
(`native/include/vocaret.h`). Use the safe [`vocaret`](https://crates.io/crates/vocaret)
crate unless you need the C API itself.

The bindings in `src/bindings.rs` are generated ahead of time (no bindgen at
build time). The build script only decides how to link:

| How | What you need |
|---|---|
| `VOCARET_LIB_DIR=<install tree>` (recommended) | A prebuilt install tree for your platform (`lib/`, `include/`, `lib/vocaret-link.txt`). No C++ toolchain. |
| feature `vendored` (default) | CMake 3.16+, a C++17 compiler, and git with network access: whisper.cpp is fetched at its pinned commit (or set `VOCARET_WHISPER_DIR`). |
| feature `no-link` | Nothing is linked. For `cargo check` and docs only; never enable it from a library. |

`links = "vocaret"`: one version of this crate per dependency graph.

No speech model is included. See the repository's `models/README.md`.

Licence: Apache-2.0. The native library it links contains whisper.cpp/ggml,
a Parakeet runtime and the Silero VAD model (MIT); see `THIRD_PARTY_NOTICES.md`.
