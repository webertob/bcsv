# BCSV Versioning System

## Overview

BCSV ships one version number across five distribution channels - the C++
headers, the C API natives, PyPI (`pybcsv`), NuGet (`Bcsv`) and the Unity
package - and stamps that number into every `.bcsv` file header. The system is
built so that all five agree, and so that a release/packaging build whose version
cannot be verified against git fails instead of guessing (`BCSV_STRICT_VERSION=ON`).

**`VERSION.txt` is the single source of truth.** Git tags do not supply the
version; they are only checked against it.

That ordering is deliberate. Until v1.5.13 the version was derived from
`git describe` with `VERSION.txt` as a silent fallback, so any environment where
git was unavailable produced a wrong-but-plausible version with no warning. This
is exactly how the v1.5.12 release shipped Linux natives stamped `1.5.11`: those
jobs build inside a container, git refused to read the workspace ("detected
dubious ownership"), and the build quietly fell through to a `VERSION.txt` that
release tagging never updated. Because `version::MINOR` also selects the file
codec (see `writer.hpp`), a guessed version is not merely a cosmetic provenance
error - it can change how data is encoded.

## How It Works

### Release candidates

A version is spelled `X.Y.Z`, or `X.Y.Z-rc.N` for a release candidate
(`1.6.0-rc.1`, tag `v1.6.0-rc.1`). Nothing else is accepted: not `1.6.0rc1`,
`1.6.0-rc` or `1.6-rc.1`. The suffix shows up like this:

| Where | Version of `1.6.0-rc.1` |
|---|---|
| `VERSION.txt`, tag, `bcsv::version::STRING`, `bcsv_version()`, NuGet, Unity | `1.6.0-rc.1` |
| Python (`pybcsv.__version__`, wheel and sdist names), per PEP 440 | `1.6.0rc1` |
| `version::MAJOR` / `MINOR` / `PATCH`, the file header, the installed CMake package | `1.6.0` |
| `README.md` version badge (shields.io needs the dash doubled) | `1.6.0--rc.1` |

A file written by a release candidate therefore carries the same version stamp
as one written by the final release. Python builds after an rc tag call
themselves after the next candidate (`1.6.0rc2.dev1`). The release hub
(`release-publish.yml`) accepts only `X.Y.Z`, so an rc tag publishes no release:
it only makes the three packagers build, test and archive.

The rule is `VERSION_RE` in `scripts/check_versions.py`. The CMake files and
`tag_regex` in `python/pyproject.toml` repeat it;
`tests/integration/test_versions.py` holds all of them to the same cases.

### Resolving the version

`cmake/GetGitVersion.cmake` reads `VERSION.txt` and then verifies it:

| Situation | Result |
|---|---|
| HEAD is tagged `vX.Y.Z` matching `VERSION.txt` | Version confirmed |
| HEAD is tagged `vX.Y.Z` **not** matching `VERSION.txt` | **Fatal error** |
| HEAD is untagged (development build) | `VERSION.txt` used, distance from last tag reported |
| Git unusable, `BCSV_STRICT_VERSION=OFF` | `VERSION.txt` used, reason reported |
| Git unusable, `BCSV_STRICT_VERSION=ON` | **Fatal error** |

`-DBCSV_STRICT_VERSION=ON` is set by the native packaging workflows
(`csharp-nuget.yml` and `unity-package.yml`), so those builds refuse to produce
an artifact whose version cannot be verified. `upm-branch.yml` reuses the
verified Unity Package native artifacts for the same commit and runs
`check_versions.py`; the Python wheel workflow verifies `VERSION.txt` and the
built wheel version directly (`build-and-publish.yml`); and the release hub
(`release-publish.yml`) verifies `VERSION.txt` against the tag before shipping.
Leave the CMake option off for local development from a tarball or a git-less
checkout.

### Checking every stamp

`scripts/check_versions.py` is the single implementation used by developers and
CI alike. It verifies the committed manifests (`README.md`'s Current Version
line and version badge, `unity/package.json`, `csharp/src/Bcsv/Bcsv.csproj`, and an existing
generated `python/VERSION.txt`) against `VERSION.txt`, checks that packaged
`python/LICENSE` and `unity/LICENSE.md` copies match the root `LICENSE`,
optionally cross-checks a git tag, and - most importantly - loads a **built**
shared library and asks it what version it reports:

```bash
scripts/check_versions.py                                 # committed manifests
scripts/check_versions.py --tag v1.5.13                   # and the tag
scripts/check_versions.py --native build/libbcsv_c_api.so # and the artifact
scripts/check_versions.py --python .venv/bin/python       # and the installed pybcsv
```

Checking the binary rather than the build inputs is the point: that is the check
which catches a toolchain that resolved a different version than intended. The
native packaging workflows run it against each native before uploading it; the
Python workflow checks the built wheel against the tag/`VERSION.txt`.

`--native` and `--python` are both opt-in, because both need an artifact that a
bare checkout does not have. `--python` is additionally exact-match-only, so it
is meaningful on a release commit and not on a dev tree - see below.

### The installed Python package drifts differently

An editable `pybcsv` install is a build artifact like any native, and it goes
stale in two ways the manifest checks cannot see:

- **A stale label.** scikit-build-core's editable install auto-rebuilds the
  compiled extension when it is imported, but does *not* regenerate
  `_version.py`. After a release bump the extension therefore carries the new
  code under the *old* version string. A v1.5.17 checkout reported
  `pybcsv.__version__ == '1.5.16'` with every committed manifest agreeing: the
  binary was correct and only its label was wrong. Refresh it explicitly:

  ```bash
  .venv/bin/python -m pip install -e python --no-deps --force-reinstall
  ```

- **A shadowing install.** A stray `pip install -e` into the *user* site
  (`~/.local/lib/pythonX.Y/site-packages`) leaves a `.pth` pointing at `python/`,
  so any interpreter outside the venv imports the source tree without the built
  extension and fails with `partially initialized module 'pybcsv' ... has no
  attribute 'DEFAULT_COMPRESSION_LEVEL'`. Its `bcsv2parquet` / `parquet2bcsv`
  console scripts land in `~/.local/bin` and win on `PATH` whenever the venv is
  not active. `--python` names the install by its `.dist-info` path, which is what
  distinguishes this from the stale-label case — `pybcsv.__file__` points into
  `python/` for *any* editable install, the venv's included, so it cannot.

On a dev tree `pybcsv.__version__` legitimately differs from `VERSION.txt`:
setuptools_scm resolves an untagged commit to the *next* version, so one commit
past `v1.5.17` reports `1.5.18.dev1`. A `.devN` string is normal there. A version
*behind* `VERSION.txt` is the one that means staleness.

The Python benchmark lane enforces the same equality before it measures anything
(`python/benchmarks/run_pybcsv_benchmarks.py`), and stamps `pybcsv_version`,
`pybcsv_module` and `version_drift` into its results so a run stays attributable
to a build. Pass `--allow-version-drift` to benchmark a dev tree.

### Release Workflow

1. **Bump and commit** - `scripts/update_version.sh 1.5.13` writes `VERSION.txt`,
   `unity/package.json`, `csharp/src/Bcsv/Bcsv.csproj` and `README.md`'s
   `**Current Version:**` banner and version badge (refreshing generated
   `python/VERSION.txt` if present), then runs `scripts/check_versions.py`. Update
   `CHANGELOG.md` in the same commit. Stage new files explicitly before
   committing: `git commit -a` skips them, and a missed one breaks the build for
   everyone else. `check_versions.py` warns about untracked files that tracked
   files refer to.
2. **Tag** - `git tag v1.5.13`. The tag must come *after* the bump commit;
   tagging first is what causes the mismatch this system now rejects.
3. **Push** - `git push origin master --tags`. The release workflows verify the
   tag against `VERSION.txt` and fail the release if they disagree. Push a
   release candidate's tag by name instead (`git push origin v1.6.0-rc.1`):
   `--tags` sends every local tag.

Note that no workflow commits back to the repository. `release-publish.yml`
generates `version_generated.h` only inside its own workspace, for the release
include zip (`bcsv-include-vX.Y.Z.zip`).

### Distribution

What users get:

- **Release include zip** (`bcsv-include-vX.Y.Z.zip`): `include/` with
  `bcsv/version_generated.h` already stamped for the release, plus bundled LZ4,
  zstd and xxHash headers/sources and the root `LICENSE` (with bundled notices). It
  is still a C++ header-based distribution: using it without CMake means
  compiling/linking LZ4 (`lz4.c`, `lz4hc.c`), defining `XXH_INLINE_ALL` (or
  compiling `xxhash.c`), and **defining `BCSV_HAS_BATCH_CODEC=1`** and linking
  threads. Only CMake sets that define for you; without it, files with the
  default settings can neither be written nor read. zstd is optional: compile
  `zstd.c` and define `BCSV_HAS_ZSTD=1`, or leave both out.
- **Repository checkout / tarball**: `version_generated.h` is gitignored and
  generated by CMake into `<build>/include/bcsv/` from `VERSION.txt`. A clean
  checkout cannot be included directly; run CMake or generate the header from
  `VERSION.txt`.
- **CMake install / package**: headers (including the generated version header),
  `libbcsv_c_api`, CLI tools and the `bcsv::bcsv` CMake package config.
- Version is accessible in code via `bcsv::getVersion()`, `bcsv::version::MAJOR`
  / `MINOR` / `PATCH` (or `bcsv::VERSION_MAJOR` etc.), and `bcsv_version()` in C.

## File Structure

```
bcsv/
├── VERSION.txt                  # SINGLE SOURCE OF TRUTH
├── README.md                    # Current Version line verified against VERSION.txt
├── .github/workflows/
│   ├── release-publish.yml      # Release hub: gate + GitHub release + include zip
│   ├── build-and-publish.yml    # PyPI sdist/wheels (test-build-archive spoke)
│   ├── csharp-nuget.yml         # NuGet natives + package (spoke)
│   ├── unity-package.yml        # Unity natives + .tgz (spoke)
│   ├── upm-branch.yml           # Unity install-by-git-URL branch (follows hub)
│   ├── ci.yml                   # Manual/weekly/`ci/**` cross-platform CI + version checks
│   └── benchmark.yml            # Manual/tag benchmark runs
├── cmake/
│   ├── GetGitVersion.cmake      # Reads VERSION.txt, verifies against git tags
│   ├── version.h.in             # Template for version_generated.h
│   └── bcsvConfig.cmake.in      # Installed CMake package config
├── include/bcsv/
│   └── version_generated.h      # NOT tracked; generated into <build>/include/bcsv/
├── scripts/
│   ├── check_versions.py        # Verify stamps/license copies, incl. --tag/--native/--python
│   ├── update_version.sh        # Bump VERSION.txt, README banner, unity/package.json, Bcsv.csproj
│   └── validate_version.sh      # Wrapper around check_versions.py
├── tests/
│   └── version_gate_test.cpp    # Rule A/B/C file-format gate tests
├── unity/package.json           # Mirrors VERSION.txt
├── csharp/src/Bcsv/Bcsv.csproj  # Mirrors VERSION.txt
└── CMakeLists.txt               # Uses VERSION_STRING from VERSION.txt
```

## Usage Examples

### For Developers

#### Check Current Version
```bash
# From repository root
bash scripts/validate_version.sh
```

#### Set the Release Version
```bash
# Writes VERSION.txt, README.md's version banner and badge, unity/package.json
# and Bcsv.csproj (and refreshes generated python/VERSION.txt if present),
# then verifies all stamps. Update CHANGELOG.md in the same commit.
bash scripts/update_version.sh 1.5.13
```

#### Development Build
```bash
cmake -B build            # Reads VERSION.txt, verifies it against git tags
cmake --build build
```

### For End Users

#### Using the C++ Headers
```cpp
#include <bcsv/bcsv.h>
#include <iostream>

int main() {
    std::cout << "Using BCSV version: " << bcsv::getVersion() << std::endl;
    std::cout << "Major: " << bcsv::VERSION_MAJOR << std::endl;
    std::cout << "Minor: " << bcsv::VERSION_MINOR << std::endl;
    std::cout << "Patch: " << bcsv::VERSION_PATCH << std::endl;
    return 0;
}
```

Compile via the CMake target `bcsv::bcsv` (recommended), or with the release
include zip plus the bundled LZ4/zstd/xxHash sources; see the Distribution section.
The headers include `<bcsv/version_generated.h>`, which CMake generates into
`<build>/include/bcsv/` from `VERSION.txt` and the release zip stamps.

## Creating a New Release

### Option 1: Command Line (recommended)
```bash
bash scripts/update_version.sh 1.5.13
# Update CHANGELOG.md in the same commit
git status --short                  # new files are listed as '??'
git add -u && git add <new files>   # `git commit -a` would leave new files out
git commit -m "release: 1.5.13"
git tag v1.5.13
git push origin master --tags
```

Creating a tag from the GitHub web interface is **not** sufficient on its own:
the bump commit must exist first, or the release workflows will reject the tag.

### Option 2: Annotated Tag With Release Notes
Bump and commit first, then create the annotated tag on that commit:
```bash
bash scripts/update_version.sh 1.0.4
# Update CHANGELOG.md and stage as in option 1, then:
git commit -m "release: 1.0.4"
git tag -a v1.0.4 -m "Release version 1.0.4

- Added new feature X
- Fixed bug Y
- Improved performance Z"

git push origin master v1.0.4
```

## Version Format

BCSV uses [Semantic Versioning](https://semver.org/) with a **unified version**:
since v1.5.0, the library version and the binary file format version are one and
the same.  The single version comes from `VERSION.txt` and is stamped into every
`.bcsv` file header.

- **MAJOR**: Incompatible API *and* wire-format changes (breaking in both directions)
- **MINOR**: New functionality that **changes the wire format** — new codecs, new
  column types, new header sections, new feature-flag bits.  A reader built
  before the bump cannot open a file that uses one (Rule B below).
- **PATCH**: Everything else that is backward compatible — bug fixes, and
  **additive API surface that leaves the wire format untouched**: a new keyword
  argument, a new CLI flag, a new binding method, a new tool.

Because the version number is *also* the file-format version stamped into every
header, spending a MINOR on a language-binding addition would falsely signal a
format change to every reader.  That is why additive API lands as PATCH here and
not as MINOR, which a strict reading of SemVer alone would suggest.

**Lock step means version parity, not feature parity.** All five channels ship
the same number, because that number is also the file-format version. A release
may well add something to only one binding — a Python keyword argument, a C#
helper — and the other four still bump. What each binding actually exposes at a
given version is recorded in the feature matrix in
[docs/API_OVERVIEW.md](docs/API_OVERVIEW.md); keep it current in the same commit
as the feature, or it goes stale silently.

**The deciding question:** *does a reader that predates this change still open
every file the new code writes?*

| Answer | Bump |
|---|---|
| Yes | **PATCH** |
| No — new files need the new reader | **MINOR** |
| No in both directions | **MAJOR** |

### Examples

- `v1.5.0` → `1.5.0` (Unified version baseline)
- `v1.5.1` → `1.5.1` (Bug fix — wire format identical to 1.5.0)
- `v1.5.15` → `1.5.15` (New `null_policy` argument on `parquet_to_bcsv` — additive
  API, wire format identical to 1.5.14, so every 1.5.x reader opens its output)
- `v1.6.0` → `1.6.0` (New codec or feature — can still read 1.5.x files)
- `v2.0.0` → `2.0.0` (Breaking — cannot read v1.x files, and vice versa)

### Development Versions

The native library never invents a dev suffix: `version_generated.h` always
contains the version from `VERSION.txt`, and CMake reports the distance from the
last tag as build context (e.g. `Version 1.5.25 (VERSION.txt, development build
at v1.5.25-2-g1d89d24)`). Python is different: an untagged pybcsv checkout uses
setuptools_scm and resolves to the *next* version with a `.devN` suffix (e.g.
`1.5.18.dev1` one commit past `v1.5.17`); that is expected on a dev tree, while a
version *behind* `VERSION.txt` indicates a stale editable install (see above).
There is no `-dirty` library version string.

## File Format Versioning

BCSV files embed `version_major.version_minor.version_patch` in the 24-byte
fixed header.  When reading, the library checks:

```
Rule A — Major must match exactly (breaking in both directions).
         Data written in 1.x cannot be read by 2.x, and vice versa.

Rule B — Minor is backward compatible only.
         BCSV 1.6.1 can read files written by 1.5.0.
         But 1.5.0 cannot read files written by 1.6.1.

Rule C — Patch is compatible in both directions.
         Wire format must not change within a minor version.
         BCSV 1.6.5 can read files from 1.6.2 and 1.6.7.
```

Implemented in `FileHeader::readFromBinary()`, before anything behind the fixed
24-byte header is read, so it holds for every reader and tool:
```cpp
if (magic == BCSV_MAGIC_1_6 ||                // "BCS1": files of bcsv 1.6 and later
    versionMajor() != version::MAJOR ||       // Rule A
    versionMinor() > version::MINOR)          // Rule B
    → reject                                  // Rule C: patch not checked
```
Files of releases 1.0 to 1.2 have a shorter fixed header without the creation time
and are not supported; they are recognised by it, not by their version bytes, and
refused with a message that says so. A newer format must keep the version bytes
at their offsets (12, 13, 14) and start with one of the two magics; then every
1.5.27+ reader names its version.

All three rules are covered by `tests/version_gate_test.cpp`, which stamps
patched version bytes into real files.  **This gate is what makes a MINOR safe.**
A new header section or feature bit may move the packet stream precisely because
every older reader refuses the file outright rather than parsing the prefix it
recognises and then reading packets from the wrong offset.  Note the corollary
the tests also pin: `FileHeader::readFromBinary` does *not* validate `FileFlags`,
so an unknown feature bit alone is not a gate — a feature bit must ship with the
`version::MINOR` bump that gates it.  `Writer::open` drops bits this version
does not define.

One function must be kept in sync with any header change:
`FileHeader::getBinarySize(layout)` is a layout-only first-packet offset used by
`bcsvRepair` and `ReaderDirectAccess::buildFileFooter()` (`packet_scan`). Update
it with any new header section or header-size API.

## Codec Registry

Backward compatibility for minor versions is achieved through **version-gated
codec selection**.  When a new minor version introduces a new row or file codec,
the old codec is kept alongside the new one.  The library uses the file header's
minor version to select the correct codec:

```
resolveRowCodecId(fileMinor, flags)   →  RowCodecId
resolveFileCodecId(fileMinor, compressionLevel, flags)  →  FileCodecId
```

### Version → Codec Mapping

| Wire minor | Row codec selection | File codec selection |
|---|---|---|
| **5** (`1.5.x`) | Flag-only via `resolveRowCodecId(fileMinor, flags)`: `DELTA_ENCODING` → `DELTA002`, `ZERO_ORDER_HOLD` → `ZOH001`, otherwise `FLAT001` | Compression level + flags via `resolveFileCodecId(fileMinor, level, flags)`: `STREAM_MODE` selects `STREAM_001` / `STREAM_LZ4_001`; `BATCH_COMPRESS` + level > 0 selects `PACKET_LZ4_BATCH_001`; otherwise `PACKET_001` / `PACKET_LZ4_001` |

In 1.5.x the `fileMinor` parameter is reserved for future thresholds and does
not currently change selection: the flags and compression level alone select
the codec. The `FileFlags` bits map to row codecs (`ZERO_ORDER_HOLD`,
`DELTA_ENCODING`) and file structure (`STREAM_MODE`, `BATCH_COMPRESS`,
`NO_FILE_INDEX`); `NO_FILE_INDEX` skips packet-index entries (packet codecs
still write the minimal 28-byte footer; stream codecs write no footer).

*This table grows as new codecs are added in future minor versions.*

### Codec Lifecycle

- **Added**: At a minor version bump (e.g., v1.7 adds DELTA003)
- **Retained**: Old codecs live alongside new ones for backward compatibility
- **Removed**: Only on a **major** version bump (e.g., v2.0 may drop FLAT001)

### Adding a New Codec — Checklist

See the `HOW TO ADD A NEW CODEC` recipe comments in `definitions.h` (above
`resolveRowCodecId()` and `resolveFileCodecId()`) and the detailed recipe in
`SKILLS.md`.  A `static_assert` guardrail in `definitions.h` will **break the
build** if a new enum value is added without updating the registry.

## Troubleshooting

### Version Mismatch Errors

```bash
# Check every stamp against VERSION.txt
bash scripts/validate_version.sh
```

**"HEAD is tagged vX.Y.Z but VERSION.txt says A.B.C"** - the bump commit is
missing or the tag landed on the wrong commit. Either bump and re-tag:

```bash
bash scripts/update_version.sh X.Y.Z
git add -u                          # plus any new files, see `git status`
git commit -m "release: X.Y.Z"
git tag -f vX.Y.Z
```

**"Cannot verify version ... against git tags"** with `BCSV_STRICT_VERSION=ON` -
git could not read the repository. In a container this is almost always
ownership:

```bash
git config --global --add safe.directory "$PWD"
```

A shallow clone hides tags; use `fetch-depth: 0` in CI or `git fetch --tags`.

Never edit `version_generated.h` to resolve a mismatch - the generated header
lives at `<build>/include/bcsv/version_generated.h` (gitignored and regenerated
on every configure) and release zips stamp it from the tag. Change `VERSION.txt`
with `scripts/update_version.sh`, commit before tagging, and reconfigure. If an
ignored stale copy happens to exist under `include/bcsv/`, delete it; manual
include paths can otherwise pick it up ahead of the build-tree header.

### GitHub Actions Not Triggering
1. Check that tag follows format: `v*.*.*`
2. Ensure tag was pushed: `git push origin v1.0.4`
3. Check GitHub Actions tab for workflow runs
4. Verify repository has Actions enabled

### CMake Version Warnings
```bash
# If you see "VERSION keyword not followed by a value", VERSION.txt is
# missing or malformed - configure now fails outright with an explicit message.
cmake -B build   # Should print: Version X.Y.Z (VERSION.txt, ...)
```

### C++ shows wrong version
1. Check `VERSION.txt` and the tag relationship: `git describe --tags --exact-match`
2. Reconfigure CMake: `cd build && cmake ..`
3. Check the generated build-tree file: `<build>/include/bcsv/version_generated.h`
   (not a stale ignored copy in the source tree)

### Changing the Version (No Manual Override)
There is no manual override of the generated header. `VERSION.txt` is the single source of truth:
change it with `scripts/update_version.sh X.Y.Z` (which also updates the
`README.md` banner and packaging manifests), update `CHANGELOG.md`, commit, then
tag. Never edit `version_generated.h` or `python/VERSION.txt` by hand.

## Benefits of This System

### ✅ **For Developers**
- Automatic version management during development
- No manual version updates needed
- Clear development vs release version distinction
- Validation tools prevent version drift

### ✅ **For Users**
- Release include zip ships the generated version header for the release
- No Git dependency at configure time for a release zip or installed headers
  (CMake strongly recommended to build/link bundled LZ4/zstd/xxHash)
- Consistent version information across all builds
- Easy version checking in code (`bcsv::getVersion()`, `version::*`,
  `bcsv_version()`)

### ✅ **For Maintainers**
- Automated release process
- Reduced human error in version management
- Clear audit trail of version changes
- Consistent GitHub releases

## Verifying a Release Locally

Reproduce what CI checks before pushing a tag:

```bash
cmake -B build -DBCSV_STRICT_VERSION=ON
cmake --build build --target bcsv_c_api
scripts/check_versions.py --tag "v$(cat VERSION.txt)" \
    --native build/libbcsv_c_api.so \
    --python .venv/bin/python
```

This is the same check the packaging workflows run: the manifests agree with
`VERSION.txt`, the tag agrees with `VERSION.txt`, and the artifacts that will
actually ship - the native, and the installed Python package - report the version
they claim. Drop `--python` if you have no editable install in this checkout;
keep it before benchmarking, which is where a mislabelled build does its damage.
