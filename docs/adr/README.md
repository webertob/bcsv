# Architectural Decision Records (ADRs)

This directory records significant design decisions for the BCSV project using
lightweight [ADR format](https://adr.github.io/). Each decision is numbered
sequentially and captures the context, options considered, and rationale.

**Status values:** `Proposed` | `Accepted` | `Superseded` | `Deprecated`

## Index

| ADR | Title | Status | Date |
|-----|-------|--------|------|
| [001](0001-error-model-bool-plus-exceptions.md) | Dual error model: bool returns + exceptions | Accepted | 2026-04-19 |
| [002](0002-no-version-compatibility-check-on-read.md) | No explicit version compatibility check on read | **Superseded** by VERSIONING Rules A/B/C + `tests/version_gate_test.cpp` | 2026-04-19 (superseded 2026-12-28) |
| [003](0003-little-endian-only-wire-format.md) | Little-endian-only wire format | Accepted | 2026-04-19 |
| [004](0004-uint32-for-within-row-offsets.md) | uint32_t for within-row offsets | Accepted | 2026-04-19 |
| [005](0005-vle-pessimistic-buffer-allocation.md) | VLE pessimistic buffer allocation strategy | Accepted | 2026-04-19 |
| [006](0006-c-api-type-safe-access-and-handle-lifecycle.md) | Type-safe C API cell access and idempotent handle lifecycle | Accepted | 2026-09-14 |
| [007](0007-c-api-hidden-symbol-visibility.md) | Hide all non-C-API symbols in the shared C library | Accepted | 2026-09-14 |
| [008](0008-file-magic-and-header-sections.md) | New file magic; schema and metadata as sections | Accepted | 2026-12-29 |
| [009](0009-typed-metadata-and-reserved-keys.md) | Typed metadata, reserved keys and column attributes | Accepted | 2026-12-29 |
| [010](0010-footer-bid2.md) | Footer metadata behind a second start magic | Accepted | 2026-12-29 |
| [011](0011-version-gate-inside-the-header-reader.md) | The version gate is part of reading the header | Accepted | 2026-12-29 |
| [012](0012-row-codec-delta003.md) | One new row codec for idle columns and repeated strings | Accepted | 2026-12-29 |
| [013](0013-zstd-as-block-compressor.md) | zstd is a run-time choice inside the batch codec, with vendored sources | Accepted | 2026-12-29 |
| [014](0014-small-float-types.md) | Small floats are stored like integers of the same size | Accepted | 2026-12-29 |
| [015](0015-conversion-and-downgrade.md) | Conversion copies packets; downgrade is explicit; the JSON companion is retired | Accepted | 2026-12-29 |
| [016](0016-reading-files-of-1-0-to-1-2.md) | Files of release 1.2 are read through a small header adapter; 1.0 and 1.1 are refused | Accepted | 2026-12-29 |
| [017](0017-async-writer.md) | AsyncWriter: a bounded row queue in front of an unchanged Writer | Accepted | 2027-01-01 |
| [018](0018-column-projected-decode.md) | Column-projected Delta002 decode for selected columns | Accepted | 2027-01-01 |
| [019](0019-pipes.md) | Reader and Writer on streams that cannot seek | Accepted | 2027-01-02 |
| [020](0020-diff-patch-merge.md) | Diff, patch and merge of rows | Accepted | 2027-01-02 |

ADRs 008–016 belong to 1.6.0; 017–020 belong to 1.6.1. How the parts fit together is in
[ARCHITECTURE.md](../../ARCHITECTURE.md), the file format in [FORMAT.md](../FORMAT.md).
