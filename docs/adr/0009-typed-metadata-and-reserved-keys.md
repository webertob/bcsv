# ADR-0009: Typed metadata, reserved keys and column attributes

**Status:** Proposed
**Date:** 2026-12-29
**Features:** F1, F2, F3

## Context

Files need key/value metadata, column attributes such as units, and provenance of Parquet conversions. The legacy
companion had two levels with the same key names (`source_sha256`), and a consumer read the wrong one.

## Decision

1. One flat, sorted map of UTF-8 keys to typed values. Eight types: NULL, BOOL, INT64, UINT64, DOUBLE, STRING, JSON, BYTES.
   Integers use as few bytes as needed. Every value has a length. Keys are always front-coded.
2. Column attributes and provenance are ordinary keys with the reserved prefix `bcsv.`: `bcsv.col.<index>.<attribute>` and
   `bcsv.provenance.<name>`. The setter accepts only registered reserved keys; the decoder accepts all.
3. `metadata()` returns user pairs only. `headerMetadata()` and `footerMetadata()` return everything.
4. A key may be in the header or in the footer, not in both.
5. JSON is stored as text and never parsed by the core.
6. **Hints (`volatile`, `monotonic`, …) can only influence the encoder.** It may use one to choose between encodings that every
   decoder understands. So a wrong, missing or unknown hint can never make a file unreadable. 1.6.0 needs no codec that uses one.
7. Caps: 8 MiB per section before compression, 1024 bytes per key.

## Options considered

- **Exact-width types (I8 … U64, F32, F64).** Rejected: more types in five APIs for no smaller files.
- **A separate section for column attributes.** Rejected: a second grammar and API for the same kind of data. Front coding
  and LZ4 remove the repeated key prefix.
- **CBOR or MessagePack.** Rejected: a new dependency, better only for large nested documents.
- **A 1 MiB cap.** Rejected: 65535 columns with several attributes exceed it, and raising it in a patch release would
  create files that an earlier 1.6 reader refuses.

## Consequences

- F2 and F3 need no format of their own.
- Tools that reorder or drop columns must renumber `bcsv.col.<index>` keys.
- Restoring Parquet nulls is a check (`nulls_filled` equals the NaN count), not a guess.
