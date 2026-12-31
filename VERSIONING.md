# BCSV Versioning

BCSV has one version number. The C++ headers, the C library, PyPI (`pybcsv`),
NuGet (`Bcsv`) and the Unity package all carry it, and it is written into the
header of every `.bcsv` file.

**`VERSION.txt` is the single source of truth.** Git tags do not supply the
version; they are only checked against it.

## Which number to raise

The deciding question: *does a reader that predates the change still open every
file that the new code writes?*

| Answer | Raise | Examples |
|---|---|---|
| Yes | **PATCH** | bug fixes; additive API such as a new argument, tool or binding method |
| No, new files need a new reader | **MINOR** | new codec, column type, header section or flag |
| No, and old files are no longer read | **MAJOR** | |

The number is also the file format version, so additive API is a PATCH release,
although Semantic Versioning alone would suggest MINOR.

All distribution channels have the same number, which does not mean the same
features: the [feature matrix](docs/API_OVERVIEW.md#feature-matrix) says what
each language offers. Keep it current in the commit that adds a feature.

## File format rules

```text
Rule A: the major version must match.
Rule B: the minor version of the file must not be newer than that of the reader.
        1.6 reads files of 1.5; 1.5 does not read files of 1.6.
Rule C: the patch version does not matter, in both directions.
        The format never changes within a minor version.
```

`FileHeader::readFromBinary()` checks this before it reads anything behind the
fixed header, so it holds for every reader and tool:

1. A file starts with one of two magics: `BCS1` for 1.6 and every later 1.x,
   `BCSV` up to 1.5. Magic and version must fit together, anything else is damage.
   The new magic makes programs up to 1.5.26 refuse 1.6 files; from 1.5.27 on
   they name the version.
2. Rules A and B.
3. The flags. In a `BCS1` file an unknown bit or an impossible combination is
   damage. In a `BCSV` file the bits 5 to 15 are ignored, because writers up to
   1.5.26 stored whatever the caller passed.

Files of releases 1.0 to 1.2 have a shorter header. They are recognised by its
layout, not by their version bytes. Those of 1.2 are read; those of 1.0 and 1.1
are refused by a message that says so. The exact rules are in
[docs/FORMAT.md](docs/FORMAT.md), section 2 and appendix A.

**Promise for every later 1.x version:** the magic `BCS1`, and the creation time
and version bytes at their offsets. So every reader from 1.5.27 on can name the
version of a file that it cannot read.

The packets start at `FileHeader::headerSize()`, which counts what was really
read or written. Nothing may compute that offset from the layout.

The rules are tested by `tests/version_gate_test.cpp` and by `tests/compat/`,
which runs released readers.

## Codec registry

The flags and the compression level select the codecs, never the version. A
combination that a file of 1.5 can have means the same codec in every later
version.

| Row codec flag | Codec | Since |
|---|---|---|
| none | `FLAT001` | 1.5 or earlier |
| `ZERO_ORDER_HOLD` | `ZOH001` | 1.5 or earlier |
| `DELTA_ENCODING` | `DELTA002` | 1.5 or earlier |
| `DELTA_SPARSE` | `DELTA003` | 1.6 |

| File codec: flags and level | Codec | Since |
|---|---|---|
| `STREAM_MODE`, level 0 / above 0 | `STREAM_001` / `STREAM_LZ4_001` | 1.5 or earlier |
| level 0 | `PACKET_001` | 1.5 or earlier |
| level above 0 | `PACKET_LZ4_001` | 1.5 or earlier |
| `BATCH_COMPRESS`, level above 0 | `PACKET_LZ4_BATCH_001` | 1.5 or earlier |
| `BATCH_COMPRESS` and `ZSTD_COMPRESS`, level above 0 | `PACKET_ZSTD_BATCH_001` | 1.6 |

`NO_FILE_INDEX` selects no codec: packet files still end with the minimal 28-byte
footer, without index entries. `SCHEMA_SECTION` and `HEADER_METADATA` describe
the header.

A new codec gets a new flag and is added beside the old ones, at a minor version.
Old codecs keep their bytes and are removed only at a major version. See "Adding
a New Codec" in [SKILLS.md](SKILLS.md#adding-a-new-codec).

## Release candidates

A version is `X.Y.Z`, or `X.Y.Z-rc.N` for a release candidate (`1.6.0-rc.1`, tag
`v1.6.0-rc.1`). Nothing else is accepted.

| Where | Version of `1.6.0-rc.1` |
|---|---|
| `VERSION.txt`, tag, `bcsv::version::STRING`, `bcsv_version()`, NuGet, Unity | `1.6.0-rc.1` |
| Python (`pybcsv.__version__`, wheel and sdist names), per PEP 440 | `1.6.0rc1` |
| `version::MAJOR` / `MINOR` / `PATCH`, the file header, the installed CMake package | `1.6.0` |
| `README.md` version badge (shields.io needs the dash doubled) | `1.6.0--rc.1` |

A file written by a release candidate therefore carries the same stamp as one of
the final release; files of release candidates are not supported. The release hub
(`release-publish.yml`) accepts only `X.Y.Z`, so an rc tag publishes nothing: it
only makes the three packaging workflows build, test and archive.

The rule is `VERSION_RE` in `scripts/check_versions.py`. The CMake files and
`tag_regex` in `python/pyproject.toml` repeat it;
`tests/integration/test_versions.py` holds all of them to the same cases.

## How the version is resolved

`cmake/GetGitVersion.cmake` reads `VERSION.txt` and verifies it:

| Situation | Result |
|---|---|
| HEAD is tagged and the tag matches `VERSION.txt` | version confirmed |
| HEAD is tagged and the tag does not match | **error** |
| HEAD is untagged (development build) | `VERSION.txt`, distance from the last tag reported |
| Git unusable, `BCSV_STRICT_VERSION=OFF` | `VERSION.txt`, reason reported |
| Git unusable, `BCSV_STRICT_VERSION=ON` | **error** |

The native packaging workflows (`csharp-nuget.yml`, `unity-package.yml`) set
`BCSV_STRICT_VERSION=ON`. Leave it off for local builds without git.

CMake writes `<build>/include/bcsv/version_generated.h`; it is not tracked. The
release include zip contains a copy. In code the version is
`bcsv::getVersion()`, `bcsv::version::MAJOR` / `MINOR` / `PATCH` and, in C,
`bcsv_version()`.

A Python build of an untagged commit names itself after the next version with a
`.devN` suffix (setuptools-scm). That is normal; a version behind `VERSION.txt`
means a stale install.

### Checking every stamp

`scripts/check_versions.py` is used by developers and CI. It compares the
committed manifests (README, `unity/package.json`, `Bcsv.csproj`,
`python/VERSION.txt` if present) and the license copies, and on request a tag, a
built library and an installed pybcsv:

```bash
scripts/check_versions.py                                 # committed manifests
scripts/check_versions.py --tag v1.6.0                    # and the tag
scripts/check_versions.py --native build/libbcsv_c_api.so # and the artifact
scripts/check_versions.py --python .venv/bin/python       # and the installed pybcsv
```

`--native` asks the library itself what version it is, which catches a build that
resolved another one than intended. `--python` demands an exact match, so it fits
release commits, not development trees.

An editable install of pybcsv keeps its old version string after a version bump,
because only the extension is rebuilt. Reinstall it:

```bash
.venv/bin/python -m pip install -e python --no-deps --force-reinstall
```

## Releasing

```bash
bash scripts/update_version.sh 1.6.0    # VERSION.txt, README, Unity and NuGet manifests
# update CHANGELOG.md and unity/CHANGELOG.md
git status --short                      # new files are listed as '??'
git add -u && git add <new files>       # `git commit -a` would leave them out
git commit -m "release: 1.6.0"
git tag v1.6.0                          # after the bump commit
git push origin master
git push origin v1.6.0                  # push tags by name: --tags sends every local one
```

Creating the tag on the GitHub web page is not enough: the bump commit must exist
first. No workflow commits back to the repository.

Before a release, check what CI will check:

```bash
cmake -B build -DBCSV_STRICT_VERSION=ON
cmake --build build --target bcsv_c_api
scripts/check_versions.py --tag "v$(cat VERSION.txt)" --native build/libbcsv_c_api.so
```

## Troubleshooting

**"HEAD is tagged vX.Y.Z but VERSION.txt says A.B.C"**: the bump commit is missing
or the tag is on the wrong commit. Run `scripts/update_version.sh X.Y.Z`, commit,
and move the tag.

**"Cannot verify version ... against git tags"** with `BCSV_STRICT_VERSION=ON`: git
cannot read the repository. In a container this is usually ownership
(`git config --global --add safe.directory "$PWD"`). A shallow clone has no tags:
use `fetch-depth: 0` or `git fetch --tags`.

**C++ reports the wrong version**: reconfigure CMake, and delete a stale
`include/bcsv/version_generated.h` in the source tree if there is one. Never edit
a generated version file; change `VERSION.txt` with `scripts/update_version.sh`.
