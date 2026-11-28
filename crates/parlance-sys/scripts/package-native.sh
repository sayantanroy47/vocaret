#!/usr/bin/env sh
# Copies the native sources into this crate, so that `cargo package` and
# `cargo publish` produce a crate that can build the library itself (feature
# `vendored`). Cargo only packages files inside the crate directory, and the
# sources live in native/ at the repository root.
#
#   sh crates/parlance-sys/scripts/package-native.sh          # copy
#   cargo package -p parlance-sys --allow-dirty               # or cargo publish
#   sh crates/parlance-sys/scripts/package-native.sh --clean  # remove the copy
#
# The copy (crates/parlance-sys/native/, THIRD_PARTY_NOTICES.md) is ignored by
# git. While it exists, build.rs builds from it instead of ../../native, so
# remove it again after packaging.
#
# whisper.cpp is not copied. CMake fetches the pinned commit at build time
# (needs git and network), or uses PARLANCE_WHISPER_DIR. A consumer that
# cannot do that links a prebuilt install tree with PARLANCE_LIB_DIR.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
crate=$(cd "$here/.." && pwd)
root=$(cd "$crate/../.." && pwd)

rm -rf "$crate/native" "$crate/THIRD_PARTY_NOTICES.md"
if [ "${1:-}" = "--clean" ]; then
    echo "removed $crate/native"
    exit 0
fi

mkdir -p "$crate/native"
cp "$root/native/CMakeLists.txt" "$crate/native/"
for d in cmake include src third_party_src patches assets; do
    cp -R "$root/native/$d" "$crate/native/$d"
done
# Licence texts: the crate's own (kept in sync with the repository root) and
# the notices for the code the native library links in.
cp "$root/LICENSE" "$root/NOTICE" "$root/THIRD_PARTY_NOTICES.md" "$crate/"
cp "$root/LICENSE" "$root/NOTICE" "$root/crates/parlance/"
echo "copied the native sources to $crate/native"
