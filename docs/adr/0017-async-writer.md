# ADR-0017: AsyncWriter — a bounded row queue in front of an unchanged Writer

**Status:** Accepted
**Date:** 2027-01-01
**Features:** WP9 (1.6.1)

## Context

`Writer::flushAsync()` (1.5.23) moves the compression and write of a closed packet
to the batch codec's background thread, but `writeRow()` still serializes every
row and blocks at a packet boundary while the previous packet is still in flight.
Recorders that flush every second, or write to storage with multi-second stalls,
saw `flush()` wait for the stall.

A prototype (`study/async-writer`, measured 2026-11-09 on a 315-column recording
at 1 kHz, flush every 1 s, level 6) put the whole writer behind one worker thread:
with the back end stalling 2 s in 3 s, maximum `flush()` was 2007 ms synchronous,
1006 ms with `Writer::flushAsync()` (one packet in flight) and 0.01 ms with
`AsyncWriter`; mean `write_row` was 6.1 / 6.3 / 4.3 µs, and the worker cost about
1.4 µs CPU per row.

## Decision

1. Add `bcsv::AsyncWriter<LayoutType, RowCodec = RowCodecDelta002<LayoutType>>`
   (`include/bcsv/async_writer.h/.hpp`), additive and opt-in. It satisfies
   `WriterConcept` and offers `open()`, `close()`, `flush()`, `flushAsync()`,
   `row()`, `writeRow()`, `write()`, plus `tryWriteRow()`, `rowsWritten()`,
   `pending()`, `isAsync()`, `queueCapacity()`, and the metadata and
   creation-time setters of `Writer`.
2. One worker thread drives an unchanged `Writer` over a bounded SPSC ring of
   pre-allocated rows. `writeRow()` blocks while the ring is full; `tryWriteRow()`
   refuses without touching the row; nothing is dropped. `queueRows == 0` is a
   synchronous pass-through with no thread.
3. The worker replays the caller's exact write/flush/close sequence, so files are
   byte-identical to a synchronous `Writer` for the same rows, flush points and
   `creation_time`.
4. `flush()` keeps `Writer::flush()`'s durability guarantee (it returns once every
   earlier row is in the OS); `flushAsync()` only enqueues the flush point.
5. Worker errors are sticky: the first is rethrown by the next call and every
   later call, and `close()` always finalizes and joins before rethrowing. The
   message names how many rows were accepted and encoded.
6. `setMetadata()` and `setCreationTime()` apply before `open()`, as on `Writer`
   (calling them while open throws `std::logic_error`). `setFooterMetadata()` may
   also be called while open: the metadata is queued for the worker and applied
   in queue order before `close()`. Errors from that call surface like any other
   worker error.
7. Compiled only with `BCSV_ENABLE_ASYNC_WRITER` (CMake option, default ON;
   defines `BCSV_HAS_ASYNC_WRITER`), so bare-metal builds without `<thread>` do
   not include it. pybcsv binds `AsyncWriter` with the same `row_codec` selection
   as `Writer` (`delta`, `delta_sparse`, `zoh`, `flat`). No C, C# or Unity
   surface in 1.6.1.

## Options considered

- **Unbounded queue.** Rejected: hides back-pressure and lets memory grow without
  bound.
- **A second writer implementation with its own row and file codecs.** Rejected:
  duplicates encoding and packet state; the unchanged `Writer` on a worker gives
  identical bytes with one implementation.
- **Queue pointers to the caller's row.** Rejected: recorders refill one row in
  place; rows are copied into the ring.
- **Expose in every binding now.** Rejected: C, C# and Unity already have
  `flush(wait=false)` (1.5.23); a managed async writer can follow later without a
  format or API break.

## Consequences

- Recording applications get a non-blocking `writeRow()` at the cost of one row
  per ring slot (default 1024 entries; memory ≈ `queueRows × row size`).
- Files stay crash-readable up to the rows the worker has handed to the inner
  `Writer`; `flush()` is the durability point.
- `isPoisoned()` is always false: a rejected row is a sticky worker error, and
  recovery is close and reopen, as with other worker errors.
- Tests: byte equivalence across row/file codecs, levels and flags; durability;
  disk full; oversized row; close under load; stalled FIFO; TSan. pybcsv tests
  cover equivalence, error propagation, context manager and garbage collection.
