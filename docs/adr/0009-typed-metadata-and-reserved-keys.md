# ADR-0009: Typed metadata, reserved keys and column attributes

**Status:** Accepted
**Date:** 2026-12-29
**Features:** F1, F2, F3

## Context

Files need key/value metadata, column attributes such as units, and provenance of Parquet conversions. The legacy
companion had two levels with the same key names (`source_sha256`), and a consumer read the wrong one.

## Decision

1. One flat, sorted map of UTF-8 keys to typed values. Eight types: NULL, BOOL, INT64, UINT64, DOUBLE, STRING, JSON, BYTES.
   Integers use as few bytes as needed. Every value has a length. Keys are always front-coded.
2. Column attributes and provenance are ordinary keys with the reserved prefix `bcsv.`: `bcsv.col.<index>.<attribute>` and
   `bcsv.provenance.<name>`. The setter accepts only registered reserved keys with their registered type; the decoder accepts all.
   Copying uses whole `Metadata` objects or `selectColumns()`, never the setter, so keys of newer patch releases survive.
3. `metadata()` returns user pairs only. `headerMetadata()` and `footerMetadata()` return everything.
4. A key may be in the header or in the footer, not in both.
5. JSON is stored as text and never parsed by the core.
6. **Hints (`volatile`, `monotonic`, …) can only influence the encoder.** It may use one to choose between encodings that every
   decoder understands. So a wrong, missing or unknown hint can never make a file unreadable. In rc.1 hints are only stored; no codec uses them.
7. Limits: 1024 bytes per key, and 32 MiB for the sum of (64 + key + value) over all entries, counted while decoding.
8. There is one encoding for given content. A decoder rejects every other one.

## Options considered

- **Exact-width types (I8 … U64, F32, F64).** Rejected: more types in five APIs for no smaller files.
- **A separate section for column attributes.** Rejected: a second grammar and API for the same kind of data. Front coding
  and LZ4 remove the repeated key prefix.
- **CBOR or MessagePack.** Rejected: a new dependency, better only for large nested documents.
- **A cap on the stored or uncompressed size only.** Rejected: 78,705 bytes with front-coded keys expand to 1478 MiB (architecture review).
- **A cap on key and value bytes without a charge per entry.** Rejected: 93,489 bytes with 1.7 million tiny entries need 167 MiB in memory but
  hold only 6.4 MiB of keys.
- **A 1 MiB cap.** Rejected: 65,535 columns with one attribute need 5.4 MiB by this count, with five 29.6 MiB. Raising the limit in a patch release would
  create files that an earlier 1.6 reader refuses.

## Consequences

- The list of registered keys is in the [design document](../design/1.6.0/ARCHITECTURE.md), section 4.2.
- F2 and F3 need no format of their own.
- Tools that reorder or drop columns must renumber `bcsv.col.<index>` keys.
- Restoring Parquet nulls is a check (`nulls_filled` equals the NaN count), not a guess.
