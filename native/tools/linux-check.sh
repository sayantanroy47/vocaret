#!/usr/bin/env bash
# Builds and tests the native core with the system g++/clang on Linux (used
# for the WSL Ubuntu-22.04 runs; works on any Linux box).
#
#   native/tools/linux-check.sh [release|tsan|asan|all] ...
#
#   release  whisper ON, RelWithDebInfo, full ctest (whisper tests skip without models)
#   tsan     PARLANCE_WHISPER=OFF, -fsanitize=thread, fake-backend tests
#   asan     PARLANCE_WHISPER=OFF, -fsanitize=address,undefined, fake-backend tests
#
# Build trees go to $PARLANCE_BUILD_ROOT (default ~/parlance-build) so that a
# slow source mount (/mnt/b under WSL) is only read, never written.
set -euo pipefail

SRC="${PARLANCE_SRC:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
OUT="${PARLANCE_BUILD_ROOT:-$HOME/parlance-build}"
JOBS="$(nproc)"
mkdir -p "$OUT"

configure_and_build() {
    local name="$1"
    shift
    local dir="$OUT/$name"
    echo "=== [$name] configure ($SRC -> $dir)"
    cmake -S "$SRC" -B "$dir" -G "Unix Makefiles" "$@" >"$OUT/$name.configure.log" 2>&1 ||
        { cat "$OUT/$name.configure.log"; return 1; }
    grep -E "^-- parlance:" "$OUT/$name.configure.log" || true
    echo "=== [$name] build"
    cmake --build "$dir" -j "$JOBS" 2>&1 | grep -E "warning|error|Error" | grep -v "third_party" || true
    cmake --build "$dir" -j "$JOBS" >/dev/null
}

run_ctest() {
    local name="$1"
    shift
    local dir="$OUT/$name"
    echo "=== [$name] ctest"
    # GCC 11's TSan/ASan runtimes do not cope with the high mmap entropy of
    # recent kernels (WSL2 6.x): TSan dies with "unexpected memory mapping",
    # ASan intermittently loops forever printing "AddressSanitizer:DEADLYSIGNAL".
    # Run them with ASLR disabled, and never write a core of the shadow map.
    local prefix=()
    if [ "$name" != "release" ] && command -v setarch >/dev/null; then prefix=(setarch "$(uname -m)" -R); fi
    ulimit -c 0
    (cd "$dir" && "${prefix[@]}" ctest --output-on-failure "$@")
}

mode="${1:-all}"
case "$mode" in
release | all)
    configure_and_build release -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPARLANCE_WHISPER=ON
    run_ctest release
    echo "=== [release] install + manifest-only C consumer"
    rm -rf "$OUT/release-dist" "$OUT/link-check"
    cmake --install "$OUT/release" --prefix "$OUT/release-dist" >/dev/null
    find "$OUT/release-dist" -type f | sort
    cat "$OUT/release-dist/lib/parlance-link.txt"
    cmake -S "$SRC/tools/link-check" -B "$OUT/link-check" -DPARLANCE_DIST="$OUT/release-dist" \
        -DCMAKE_BUILD_TYPE=Release >"$OUT/link-check.configure.log" 2>&1 || { cat "$OUT/link-check.configure.log"; exit 1; }
    grep "link-check:" "$OUT/link-check.configure.log" || true
    cmake --build "$OUT/link-check" -- VERBOSE=1 2>&1 | grep -E " -o link_check " | sed 's/^.* -o link_check /link line: /' || true
    models=()
    for m in ggml-tiny.bin ggml-parakeet-ultra-q6_k.bin; do
        if [ -f "$SRC/../models/$m" ]; then models+=("$SRC/../models/$m"); fi
    done
    "$OUT/link-check/link_check" "${models[@]}"
    ;;&
tsan | all)
    configure_and_build tsan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPARLANCE_WHISPER=OFF -DPARLANCE_SANITIZE=thread
    TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1 history_size=4" \
        run_ctest tsan -L fake ${PARLANCE_CTEST_REPEAT:+--repeat until-fail:$PARLANCE_CTEST_REPEAT}
    ;;&
asan | all)
    configure_and_build asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DPARLANCE_WHISPER=OFF -DPARLANCE_SANITIZE=address
    ASAN_OPTIONS="detect_leaks=1:disable_coredump=1" UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
        run_ctest asan -L fake ${PARLANCE_CTEST_REPEAT:+--repeat until-fail:$PARLANCE_CTEST_REPEAT}
    ;;
release | tsan) ;;
*)
    echo "usage: $0 [release|tsan|asan|all]" >&2
    exit 2
    ;;
esac
