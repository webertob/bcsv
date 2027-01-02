# BCSV Thread Safety Model

## Overview

BCSV is a **single-threaded** library. All public types (`Layout`, `Writer`,
`Reader`, `Row`, `FileHeader`, `FileFooter`, etc.) must be accessed from a
single thread at a time. No internal locking or atomic synchronisation is
provided on the data path.

## Rationale

The library is designed for maximum throughput on time-series telemetry data.
Adding mutex or atomic overhead on every row write/read would measurably hurt
the hot path for the primary use case (high-frequency sensor logging).

## Structural Lock

`Layout::Data` contains a plain `uint32_t` counter
(`structural_lock_count_`) that prevents accidental schema mutations while a
`Writer` or `Reader` holds the layout open. This is a *logical* lock (an
assertion guard), **not** a thread-safety mechanism.

- `LayoutGuard` increments the counter on construction, decrements on
  destruction.
- `Layout::addColumn()` / `Layout::clear()` throw if the counter is > 0.
- The counter is **not** atomic; concurrent `LayoutGuard` creation from
  multiple threads is undefined behaviour.

## Safe Usage Patterns

| Pattern | Safe? | Notes |
|---------|-------|-------|
| Single-threaded write → close → single-threaded read | ✅ | Normal usage |
| Separate `Writer` instances, each on its own thread, each owning its own `Layout` | ✅ | No shared state |
| Multiple threads sharing the same `Layout` and/or `Writer` | ❌ | Data race |
| Reading a file from one thread while another writes to it | ❌ | File-level conflict |

## Embedding in Multi-Threaded Applications

If your application requires concurrent access:

1. **Serialise access** with an external mutex around `Writer`/`Reader` calls.
2. **Use per-thread instances** — each thread creates its own `Layout`,
   `Writer`, and `Reader` objects writing to separate files.
3. **Post-merge** — write per-thread files and merge them after all threads
   complete.

## The C API Surface

The `extern "C"` layer (`bcsv_c_api.h` / `src/bcsv_c_api.cpp`) follows the
same one-handle-one-thread contract: a `bcsv_writer_t`, `bcsv_reader_t`, etc.
is owned by one thread at a time, exactly like the C++ object behind it. Two
process-wide structures exist, both off the per-row hot path:

- **Handle registry** (ADR-0006): a mutex-guarded map from handle to kind,
  consulted only by create/destroy calls. It makes `*_destroy` idempotent
  across threads — a managed finalizer racing a manual dispose cannot
  double-free — but it does NOT make the handle itself safe for concurrent
  use. `bcsv_shutdown()` follows the same rule: call it from one thread when
  no other thread is inside this API.
- **Error channel**: `bcsv_last_error()` is thread-local, as are the reusable
  debug-string buffers backing `bcsv_row_to_string()` and
  `bcsv_layout_to_string()` (valid until the next call on that thread), so
  threads never observe each other's errors or debug strings.
  `bcsv_row_get_string()` is different: it returns a pointer into the Row's own
  internal string storage, valid until that cell changes — it is **not** a
  thread-local buffer and carries the handle's one-owner rule, like every other
  Row accessor.
- **Columnar read state** (`bcsv_reader_read_columns`): process-wide table
  keyed by reader handle, mutex-guarded at lookup only; the per-batch
  dereference still assumes the one-owner rule.

## Future Considerations

If thread-safe operation becomes necessary in the future, the recommended
approach is a thin wrapper class (`ThreadSafeWriter`) that wraps a
`std::mutex` around the public API, rather than adding locking to the core
library.

## Internal Threading: the Batch File Codec

`convertFile()` also starts a thread when it copies a closed file: it checks the packets while they
are copied and ends before the call returns.

One component is internally multi-threaded: `FileCodecPacketBatch001`
(selected by `FileFlags::BATCH_COMPRESS`, the default codec) owns a single
background `std::jthread` that performs packet compression/decompression and
all stream I/O. This does **not** change the public contract — `Writer` and
`Reader` remain single-threaded objects — but it imposes internal rules:

- **Stream ownership**: while a background task is in flight, the background
  thread exclusively owns the file stream. The main thread must not touch it,
  not even to poll `rdstate()`. The same holds for a stream that was given to
  `open()` (a pipe): do not use it until `close()`. `Reader::readNext()` therefore queries
  liveness via `FileCodecDispatch::readGood()`, which the batch codec answers
  from main-thread-owned state.
- **Error propagation**: exceptions on the background thread are captured in
  an `std::exception_ptr` guarded by the codec mutex and rethrown on the main
  thread at the next synchronization point — packet boundary, `flush()`,
  `flushAsync()`, or `close()`. They are never checked on the per-row fast path (no locking per
  row). `finalize()` rethrows unconditionally before writing the footer, so a
  file with a failed packet never receives a clean footer.
- **Non-blocking flush** (1.5.23): `Writer::flushAsync()` closes the packet
  like `flush()` but leaves its compression, write and OS flush to the
  background thread, so the stream belongs to that thread until the task ends.
  At most one packet is in flight; the next `flush()`, `flushAsync()` with new
  rows, packet boundary or `close()` waits for it. Any call that touches the stream with an empty packet
  (`flush()` included) first waits for the background thread to go idle.
- **EOF signalling**: end-of-data is communicated exclusively through codec
  state (`bg_has_next_packet_`), never through stream flags; the background
  thread restores a defined stream state on every task exit.

The `clang-tsan` CMake preset builds the test suite under ThreadSanitizer to
guard these invariants:

```bash
cmake --preset clang-tsan
cmake --build --preset clang-tsan-build --target bcsv_gtest bcsvRepair -j
./build/clang-tsan/bin/bcsv_gtest --gtest_filter='*Batch*:*LZ4*:FileCodec*:FileConvert*'
```
