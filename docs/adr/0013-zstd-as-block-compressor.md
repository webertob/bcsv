# ADR-0013: zstd is a run-time choice inside the batch codec, with vendored sources

**Status:** Proposed
**Date:** 2026-12-29
**Features:** F5 (E3)

## Context

zstd compresses packets better than LZ4. The batch codec (about 1000 lines with a background thread, back-pressure and error
transfer) depends on the compressor in only a few places. Lead decision: every shipped artifact can read and write zstd;
embedded builds can leave it out. The Python sdist must build without network access.

## Decision

1. One class `FileCodecPacketBatch001` with a `BlockCodec` that is LZ4 or zstd at run time. The packet framing is the same.
   The compressor is called once per packet, so the choice costs nothing.
2. Flag `ZSTD_COMPRESS`, valid only together with `BATCH_COMPRESS`. The level 1–9 is the zstd level.
3. CMake option `BCSV_ENABLE_ZSTD`, default ON. A build with OFF refuses zstd files with a text that names the option.
4. Header and footer sections always use LZ4, so every build can read schema and metadata.
5. **zstd 1.6.0 is vendored as one generated file** in `include/zstd-1.6.0/`, next to LZ4 and xxHash: compression and
   decompression only, no threads, no dictionary builder. `scripts/vendor_zstd.sh` downloads the official release, checks its
   SHA-256 and generates the file with zstd's own script. The licence goes into `LICENSE` and its two copies.
6. It is compiled with hidden visibility, so it cannot clash with another zstd in the same process (PyArrow brings one).

## Options considered

| Source of zstd | Offline sdist | Repository | Verdict |
|---|---|---|---|
| **One generated file** | yes | +1.96 MB (0.43 MB compressed) | Chosen: same pattern as LZ4, one source for CMake and Python builds |
| The library folders as they are | yes | about the same size, 63 files | More files, more build rules, no benefit |
| Download during the build | only with extra code in the sdist step | no growth | Two download mechanisms (CMake and Python), and about 15 CI builds depend on the network |
| System library | no | no growth | Different versions give different bytes; not available on Windows and in the wheels' containers |

- **A second batch codec class.** Rejected: a copy of the threading code.
- **A template parameter.** Rejected: a second compiled copy of about 1000 lines without any gain in speed.
- **A codec byte in each packet.** Rejected: the header flag already says it.

## Consequences

- Hostile sizes: a zstd block gives at most 128 KiB and takes at least 4 bytes, so `raw_size` ≤ (`stored_size` / 4 + 1) · 128 KiB is checked before allocating.
  Decompression is one call into a buffer of that size, and the block must be exactly one frame.
- Our own code grows by about 220 lines; the vendored file is never edited or reviewed line by line.
- Each native library grows by about 0.7 MB, and a build takes about 17 s longer (one file, GCC -O3).
- Security updates of zstd need a new vendored version and a release.
- Users of the include zip without CMake compile `zstd.c` and define `BCSV_HAS_ZSTD=1`, or leave both out.
- `bcsvRepair` ≤ 1.5.25 drops the last packet of a zstd file, so all rows if there is only one (tested). Release notes must say so.
