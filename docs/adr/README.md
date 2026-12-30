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
| [008](0008-file-magic-and-header-sections.md) | New file magic; schema and metadata as sections | Accepted (magic), proposed (rest) | 2026-12-29 |
| [009](0009-typed-metadata-and-reserved-keys.md) | Typed metadata, reserved keys and column attributes | Proposed | 2026-12-29 |
| [010](0010-footer-bid2.md) | Footer metadata behind a second start magic | Proposed | 2026-12-29 |
| [011](0011-version-gate-inside-the-header-reader.md) | The version gate is part of reading the header | Proposed | 2026-12-29 |
| [012](0012-row-codec-delta003.md) | One new row codec for idle columns and repeated strings | Proposed | 2026-12-29 |
| [013](0013-zstd-as-block-compressor.md) | zstd is a run-time choice inside the batch codec, with vendored sources | Accepted | 2026-12-29 |
| [014](0014-small-float-types.md) | Small floats are stored like integers of the same size | Accepted | 2026-12-29 |
| [015](0015-conversion-and-downgrade.md) | Conversion copies packets; downgrade is explicit; the JSON companion is retired | Proposed | 2026-12-29 |
| [016](0016-reading-files-of-1-0-to-1-2.md) | Files of release 1.2 are read through a small header adapter; 1.0 and 1.1 are refused | Accepted | 2026-12-29 |

ADRs 008–016 belong to 1.6.0; the complete design is in
[docs/design/1.6.0/ARCHITECTURE.md](../design/1.6.0/ARCHITECTURE.md).
