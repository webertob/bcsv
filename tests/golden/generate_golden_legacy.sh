#!/usr/bin/env bash
# Regenerate the golden files of releases older than 1.5.0 (and of 1.5.0 built
# without git) under tests/golden/data/. Linux; needs git, a C/C++20 compiler and
# the release tags.
#
#   tests/golden/generate_golden_legacy.sh [work_dir] [dir ...]
#
# work_dir (default: <repo>/tmp/golden-legacy-gen) receives the exported sources
# and binaries. Without a dir, all directories of golden_legacy_spec.hpp are
# written. Environment: CC, CXX.
#
# As with generate_golden.sh: regenerate only when the cases change, never to
# make a failing test pass.

set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(git -C "$here" rev-parse --show-toplevel)"
work="${1:-$repo/tmp/golden-legacy-gen}"
[ $# -gt 0 ] && shift
data="$here/data"
CC="${CC:-cc}"
CXX="${CXX:-c++}"

# directory : tag : GOLDEN_API : version the build stamps (MAJOR.MINOR.PATCH)
# keep in sync with golden_legacy_spec.hpp
targets=(
    1.0.0:v1.0.0:10:1.0.0         # version is a constant of the sources
    1.0.3:v1.0.3:10:1.0.3
    1.0.3_nogit:v1.0.3:10:0.0.0   # python/setup.py without git
    1.1.0:v1.1.0:11:1.1.0
    1.1.0_nogit:v1.1.0:11:1.0.3   # cmake/GetGitVersion.cmake without git
    1.1.2:v1.1.2:11:1.1.2
    1.1.2_nogit:v1.1.2:11:1.0.3
    1.2.0:v1.2.0:12:1.2.0
    1.3.0:v1.3.0:13:1.3.0
    1.4.0:v1.4.0:13:1.4.0
    1.4.3:v1.4.3:13:1.4.3
    1.5.0_nogit:v1.5.0:13:1.0.3
)

mkdir -p "$work" "$data"
work="$(cd "$work" && pwd)"

build_and_run() {   # $1 = dir, $2 = tag, $3 = API, $4 = stamped version
    local dir="$1" tag="$2" api="$3" version="$4"
    local root="$work/$dir" src="$work/$dir/src" build="$work/$dir/build"
    rm -rf "$root"
    mkdir -p "$src" "$build/include/bcsv"

    local paths=(include)
    git -C "$repo" cat-file -e "$tag:cmake/version.h.in" 2>/dev/null && paths+=(cmake/version.h.in)
    git -C "$repo" archive "$tag" "${paths[@]}" | tar -x -C "$src"

    if [ -f "$src/cmake/version.h.in" ]; then
        local major minor patch
        IFS=. read -r major minor patch <<<"$version"
        sed -e "s/@VERSION_MAJOR@/$major/g" -e "s/@VERSION_MINOR@/$minor/g" \
            -e "s/@VERSION_PATCH@/$patch/g" -e "s/@VERSION_STRING@/$version/g" \
            "$src/cmake/version.h.in" >"$build/include/bcsv/version_generated.h"
    fi

    local lz4="$src/include/lz4-1.10.0"
    for f in lz4 lz4hc; do
        "$CC" -O2 -I"$lz4" -c "$lz4/$f.c" -o "$build/$f.o"
    done

    local inc=(-I"$build/include" -I"$build/include/bcsv" -I"$src/include" -I"$lz4" -I"$here")
    [ -d "$src/include/boost-1.89.0" ] && inc+=(-I"$src/include/boost-1.89.0")
    [ -d "$src/include/xxHash-0.8.3" ] && inc+=(-I"$src/include/xxHash-0.8.3")

    "$CXX" -std=c++20 -O1 -w -pthread -DGOLDEN_API="$api" -DBCSV_HAS_BATCH_CODEC=1 -DXXH_INLINE_ALL \
        "${inc[@]}" "$here/generate_golden_legacy.cpp" "$build/lz4.o" "$build/lz4hc.o" \
        -o "$build/generate_golden_legacy"
    "$build/generate_golden_legacy" "$data/$dir"
}

for target in "${targets[@]}"; do
    IFS=: read -r dir tag api version <<<"$target"
    if [ $# -gt 0 ] && [[ " $* " != *" $dir "* ]]; then continue; fi
    echo "== $dir"
    build_and_run "$dir" "$tag" "$api" "$version"
done

du -sh "$data"
