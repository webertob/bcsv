#!/usr/bin/env bash
# install.sh — Build and install BCSV CLI tools + library.
#
# Usage:
#   scripts/install.sh [--prefix PATH] [--uninstall]
#
# Defaults:
#   --prefix /usr/local
#
# Works on Ubuntu and CachyOS (any FHS Linux). Uses sudo only when the chosen
# prefix is not writable by the current user. A user-local prefix such as ~/.local needs no sudo and no
# ldconfig update.
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="$REPO_DIR/build/install"
# Where an installation may be recorded. Up to 1.5.25 this script built in the
# ninja-release preset's directory, so --uninstall looks there as well.
MANIFESTS=(
    "$BUILD_DIR/install_manifest.txt"
    "$REPO_DIR/build/ninja-release/install_manifest.txt"
)
PREFIX="/usr/local"
UNINSTALL=0

# ── Argument parsing ─────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
    case "$1" in
        --prefix)   PREFIX="${2:?--prefix requires a path}"; shift 2 ;;
        --prefix=*) PREFIX="${1#*=}"; shift ;;
        --uninstall) UNINSTALL=1; shift ;;
        -h|--help)
            echo "Usage: $0 [--prefix PATH] [--uninstall]"
            exit 0
            ;;
        *) echo "Unknown option: $1"; exit 1 ;;
    esac
done

# Resolve the prefix to an absolute path without requiring it to exist yet, in
# the spelling CMake records in the install manifest.
if [[ "$PREFIX" != /* ]]; then
    PREFIX="$PWD/$PREFIX"
fi
while [[ "$PREFIX" == */ && "$PREFIX" != / ]]; do
    PREFIX="${PREFIX%/}"
done

SUDO=()

run_as_root() {
    if [[ ${#SUDO[@]} -gt 0 ]]; then
        "${SUDO[@]}" "$@"
    else
        "$@"
    fi
}

is_system_prefix() {
    [[ "$PREFIX" == /usr* || "$PREFIX" == /lib* || "$PREFIX" == /lib64* ]]
}

# ── Uninstall ────────────────────────────────────────────────────────────────
if [[ $UNINSTALL -eq 1 ]]; then
    # Collect the recorded files that are still there and lie under the prefix.
    # The last line of a CMake manifest has no newline, hence the `|| [[ -n`.
    recorded=0
    files=()
    declare -A seen=()
    for manifest in "${MANIFESTS[@]}"; do
        [[ -f "$manifest" ]] || continue
        while IFS= read -r file || [[ -n "$file" ]]; do
            [[ "$file" == "$PREFIX"/* ]] || continue
            recorded=1
            if [[ -z "${seen[$file]:-}" && ( -e "$file" || -L "$file" ) ]]; then
                seen[$file]=1
                files+=("$file")
            fi
        done < "$manifest"
    done
    if [[ $recorded -eq 0 ]]; then
        echo "Error: no record of an installation in $PREFIX."
        echo "Looked in:"
        printf '  %s\n' "${MANIFESTS[@]}"
        echo "If BCSV was installed elsewhere, pass that directory with --prefix."
        exit 1
    fi

    # Directories that hold nothing but BCSV. Shared ones (bin, lib, include,
    # lib/cmake, share/doc) are left alone even when they end up empty: they
    # belong to the system or the user, not to this package.
    own_dirs=()
    for dir in include/bcsv include/lz4-1.10.0 include/zstd-1.6.0 \
               include/xxHash-0.8.3 lib/cmake/bcsv share/doc/bcsv; do
        if [[ -d "$PREFIX/$dir" ]]; then
            own_dirs+=("$PREFIX/$dir")
        fi
    done

    if [[ $EUID -ne 0 ]]; then
        for path in "${files[@]}" "${own_dirs[@]}"; do
            if [[ ! -w "$(dirname "$path")" ]]; then
                SUDO=(sudo)
                break
            fi
        done
    fi

    echo "Removing ${#files[@]} installed files from $PREFIX..."
    if [[ ${#files[@]} -gt 0 ]]; then
        printf '%s\0' "${files[@]}" | run_as_root xargs -0 rm -f --
    fi
    if [[ ${#own_dirs[@]} -gt 0 ]]; then
        run_as_root find "${own_dirs[@]}" -depth -type d -empty -delete
    fi

    if is_system_prefix && command -v ldconfig >/dev/null 2>&1; then
        run_as_root ldconfig || true
    fi
    echo "Done. BCSV uninstalled from $PREFIX"
    exit 0
fi

if [[ $EUID -ne 0 ]]; then
    if ! { mkdir -p "$PREFIX" 2>/dev/null && [[ -w "$PREFIX" ]]; }; then
        SUDO=(sudo)
    fi
fi

# ── Build ────────────────────────────────────────────────────────────────────
echo "=== BCSV install ==="
echo "Prefix : $PREFIX"
echo "Build  : $BUILD_DIR"
echo ""

cd "$REPO_DIR"

CMAKE_ARGS=(
    -S "$REPO_DIR"
    -B "$BUILD_DIR"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX="$PREFIX"
    -DBUILD_TOOLS=ON
    -DBUILD_TESTS=OFF
    -DBUILD_BENCHMARKS=OFF
    -DBUILD_EXAMPLES=OFF
)
if command -v ninja >/dev/null 2>&1; then
    CMAKE_ARGS+=(-G Ninja)
fi

echo "--- Configuring release build ---"
# Raw cmake configure (not --preset) so the declared CMake >= 3.20 floor works;
# presets require CMake >= 3.21. Tests, benchmarks and examples are disabled so
# an install does not pull GoogleTest/GoogleBenchmark or build demo binaries.
cmake "${CMAKE_ARGS[@]}"

echo ""
echo "--- Building ---"
cmake --build "$BUILD_DIR" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc 2>/dev/null || echo 2)}"

# ── Install ──────────────────────────────────────────────────────────────────
echo ""
if [[ ${#SUDO[@]} -gt 0 ]]; then
    echo "--- Installing to $PREFIX (sudo required) ---"
else
    echo "--- Installing to $PREFIX ---"
fi
run_as_root cmake --install "$BUILD_DIR" --prefix "$PREFIX"

# Register the shared library with the dynamic linker only for system prefixes.
if is_system_prefix && command -v ldconfig >/dev/null 2>&1; then
    echo ""
    echo "--- Updating ldconfig ---"
    run_as_root ldconfig || true
fi

# ── Summary ──────────────────────────────────────────────────────────────────
echo ""
echo "=== Installation complete ==="
echo ""
echo "CLI tools installed to $PREFIX/bin:"
for tool in csv2bcsv bcsv2csv bcsvHead bcsvTail bcsvHeader \
            bcsvSampler bcsvGenerator bcsvValidate bcsvRepair \
            bcsvCast bcsvCompare bcsvConvert \
            bcsvGrep bcsvSed bcsvPatch bcsvMerge; do
    if [[ -x "$PREFIX/bin/$tool" ]]; then
        echo "  $tool  $PREFIX/bin/$tool"
    else
        echo "  $tool  (not found at $PREFIX/bin/$tool)"
    fi
done

echo ""
echo "Shared library:"
if is_system_prefix && command -v ldconfig >/dev/null 2>&1; then
    ldconfig -p | grep -i libbcsv || echo "  (not found in ldconfig cache)"
else
    if [[ -e "$PREFIX/lib/libbcsv_c_api.so" ]]; then
        echo "  $PREFIX/lib/libbcsv_c_api.so"
    else
        echo "  (not found at $PREFIX/lib/libbcsv_c_api.so)"
    fi
    if [[ "$PREFIX" != /usr && "$PREFIX" != /usr/local ]]; then
        echo "  User prefix: add $PREFIX/lib to LD_LIBRARY_PATH (or rpath) if needed."
    fi
fi

echo ""
echo "Headers: $PREFIX/include/bcsv/"
echo "CMake package: $PREFIX/lib/cmake/bcsv/"
if [[ "$PREFIX" != /usr/local && "$PREFIX" != /usr ]]; then
    echo "To uninstall:  scripts/install.sh --prefix \"$PREFIX\" --uninstall"
else
    echo "To uninstall:  scripts/install.sh --uninstall"
fi
