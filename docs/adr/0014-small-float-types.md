# ADR-0014: Small floats are stored like integers of the same size

**Status:** Proposed
**Date:** 2026-12-29
**Features:** F7 (E9)

## Context

FP16 and FP8 are requested as column types. "FP8" has two common layouts. The choice cannot be changed after release.

## Decision

1. Three types: `FLOAT16` (IEEE binary16, value 12), `FLOAT8_E4M3` (13) and `FLOAT8_E5M2` (14), the last two as defined by the
   OCP 8-bit floating point specification. E4M3 has no infinity.
2. Every codec treats a small float as the unsigned integer of the same size. No floating-point arithmetic is involved.
3. Conversion from `float` rounds to nearest even. Overflow gives infinity, or NaN for E4M3.
4. The library brings its own type `SmallFloat<…>`. APIs exchange values as `float`, which is exact, and bulk buffers as raw bits.
5. A schema with one of these types always uses the sectioned header (ADR-0008), because 1.5 rejects unknown type bytes
   before it looks at the version.

## Options considered

- **One type "FP8".** Rejected: ambiguous on the wire.
- **`std::float16_t`.** Rejected: missing in several supported compilers.
- **XOR delta and prediction as for FLOAT.** Rejected: new arithmetic in every codec for one or two bytes per value.
- **FP128.** Deferred, no consumer.

## Consequences

- All bit patterns survive, including NaN payloads and −0, without special cases.
- No binding needs a half-precision type. FP8 appears as `float32` in NumPy and Arrow.
- The owner confirmed on 2026-12-29 that both FP8 types ship.
