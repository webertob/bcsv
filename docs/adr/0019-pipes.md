# ADR-0019: Reader and Writer on streams that cannot seek

**Status:** Accepted
**Date:** 2027-01-02
**Features:** E7 (1.6.1)

## Context

The tools should work in pipes. A `Writer` needs to know its position, for the packet index. A `Reader`
seeks in three cases: to check sizes in the header against the size of the file, to read the footer before the
rows, and at the end of the data, to tell an interrupted file from a damaged one.

## Decision

1. `Reader::open(std::istream&)` and `Writer::open(std::ostream&, ...)`. The rest of both classes, and every codec,
   is the same for files and pipes.
2. `detail::PipeReadBuffer` stands between the source and the codecs. It keeps everything from the position of the last
   `tellg()` on. The packet codecs call that once per packet, for the position to which they may return. So
   one packet is held, and in files without packets one row.
3. "How much is left" has the answer "unknown" for a pipe until its end was read. Sizes that a damaged file states
   are still limited by the limits of the format.
4. The footer comes last, so `hasFooter()` and `footerMetadata()` of a pipe are valid after the last row. Then the number
   of rows is checked against it, as for a file.
5. `ReaderDirectAccess` needs a file. Tools that need it, or read twice, copy a pipe to a temporary file.

## Options considered

- **Separate `StreamReader` and `StreamWriter` classes** (the plan for 1.6.1). Rejected: a second copy of the
  packet, row and end-of-file logic, and nothing that takes a `Reader`, such as `Sampler`, would work with it.
- **Always copy pipes to a file.** Rejected for tools that read from front to back: `bcsvHead` would wait for the
  end of an endless pipe, and a live recording could not be watched.

## Consequences

- A test compares pipe and file for every possible cut and a damaged bit in every byte, with 12 combinations of codecs.
- `dynamic_cast` in `detail::bytesLeft()`, once per packet.
- After damage in the middle of a pipe, up to 256 MiB of what follows is read into memory to judge it.
- C++ only. The C API, Python and C# still open files by name.
