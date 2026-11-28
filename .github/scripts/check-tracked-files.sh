#!/usr/bin/env bash
# Refuses speech model weights and large binaries among the tracked files.
# Run from the repository root: bash .github/scripts/check-tracked-files.sh
set -euo pipefail

max_bytes=2000000
allowed_model="native/assets/ggml-silero-v6.2.0.bin"

fail=0
report() {
    # $1 = file, $2 = message
    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        echo "::error file=$1::$2"
    else
        echo "error: $1: $2" >&2
    fi
    fail=1
}

while IFS= read -r -d '' f; do
    [ -f "$f" ] || continue # deleted in the working tree
    if [ "$f" != "$allowed_model" ]; then
        case "$f" in
            *.gguf | *.onnx | *.safetensors | *.bin | *.pt | *.pth | *.ckpt)
                report "$f" "model weights must not be committed (see models/README.md)"
                ;;
        esac
    fi
    size=$(wc -c < "$f")
    if [ "$size" -gt "$max_bytes" ]; then
        report "$f" "$size bytes; files over $max_bytes bytes must not be committed"
    fi
done < <(git ls-files -z)

if [ "$fail" -eq 0 ]; then
    echo "ok: no model weights or large files are tracked"
fi
exit "$fail"
