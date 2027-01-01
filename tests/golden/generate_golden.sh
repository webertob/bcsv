#!/usr/bin/env bash
# Regenerate the golden corpus (tests/golden/data/) with the sources of the
# released 1.5 tags. Linux; needs git, a C/C++20 compiler and the v1.5.* tags.
#
#   tests/golden/generate_golden.sh [work_dir]
#
# work_dir (default: <repo>/tmp/golden-gen) receives one temporary git worktree
# and build directory per tag; the worktrees are removed again.
# Environment: CC, CXX, JOBS (default 4).
#
# The committed files are the point of the corpus: regenerate only when the
# cases in golden_spec.hpp change, not to make a failing test pass. Creation
# times differ from run to run, so every file changes.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(git -C "$here" rev-parse --show-toplevel)"
work="${1:-$repo/tmp/golden-gen}"
data="$here/data"
CC="${CC:-cc}"
CXX="${CXX:-c++}"
JOBS="${JOBS:-4}"

# keep in sync with golden::versions() in golden_spec.hpp; the last one also
# records the reference readings
tags=(v1.5.0 v1.5.15 v1.5.17 v1.5.26)
reference_tag=v1.5.26

mkdir -p "$work" "$data"
work="$(cd "$work" && pwd)"

added=()
cleanup() {
    for wt in "${added[@]}"; do
        git -C "$repo" worktree remove --force "$wt" || true
    done
}
trap cleanup EXIT

build_generator() {   # $1 = tag
    local tag="$1" version="${1#v}"
    local src="$work/$tag" build="$work/build-$tag"
    git -C "$repo" worktree add --detach "$src" "$tag" >/dev/null
    added+=("$src")

    rm -rf "$build"
    mkdir -p "$build/include/bcsv"
    local major minor patch
    IFS=. read -r major minor patch <<<"$version"
    sed -e "s/@VERSION_MAJOR@/$major/g" -e "s/@VERSION_MINOR@/$minor/g" \
        -e "s/@VERSION_PATCH@/$patch/g" -e "s/@VERSION_STRING@/$version/g" \
        "$src/cmake/version.h.in" >"$build/include/bcsv/version_generated.h"

    local lz4="$src/include/lz4-1.10.0"
    for f in lz4 lz4hc; do
        "$CC" -O2 -I"$lz4" -c "$lz4/$f.c" -o "$build/$f.o"
    done

    printf '%s\n' generate_golden.cpp | xargs -P "$JOBS" -I{} \
        "$CXX" -std=c++20 -O1 -g -w -pthread -DBCSV_HAS_BATCH_CODEC=1 -DXXH_INLINE_ALL \
        -I"$build/include" -I"$src/include" -I"$lz4" -I"$src/include/xxHash-0.8.3" -I"$here" \
        "$here/{}" "$build/lz4.o" "$build/lz4hc.o" -o "$build/generate_golden"
}

for tag in "${tags[@]}"; do
    echo "== $tag"
    build_generator "$tag"
    "$work/build-$tag/generate_golden" write "$data"
done

echo "== reference readings ($reference_tag)"
"$work/build-$reference_tag/generate_golden" reference "$data"

du -sh "$data"
