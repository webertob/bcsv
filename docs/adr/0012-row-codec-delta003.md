# ADR-0012: One new row codec for idle columns and repeated strings

**Status:** Proposed
**Date:** 2026-12-29
**Features:** F4 (E1), F6 (E4)

## Context

In wide recordings most columns never change within a packet but still cost header bits in every row. Categorical strings
are written again and again. The brief asks for a bitmap of idle columns per packet and a dictionary per packet.

Both are known only at the end of the packet, but `Writer::writeRow()` serializes each row at once. In the uncompressed packet
mode, where the feature is worth most, the row then goes straight to the file. That keeps `writeRow()` constant in time
and files readable after a crash.

## Decision

1. **One** new codec Delta003, flag `DELTA_SPARSE`, name `delta_sparse`.
2. **Nobody buffers a packet.** The first row of a packet codes all columns. After it, every column is idle and costs nothing
   until the first row in which it changes. That row lists the newly active columns; from then on they have header bits.
3. Strings: the first occurrence in a packet is written in full and gets a number; repeats write the number. The empty string gets none, because its literal is one byte already. The first string that would
   exceed a limit closes the dictionary of its column until the packet ends. Limits: per column 4096 entries and 64 KiB of text, for the whole codec 65,536 entries and 4 MiB.
4. Header bits and payload follow a fixed column order, not the order of activation. The marker bit for "activation follows" exists only while a column is idle.
   The grammar is in [FORMAT.md](../FORMAT.md), section 7.
5. One implementation serves `Layout` and `LayoutStatic`.
6. **Flags select the codec, never the minor version.** The recipe in `SKILLS.md` (`fileMinor >= 7 ? DELTA003 : DELTA002`) is
   replaced. With it, unchanged Delta002 packets in a file stamped 1.6 (ADR-0015) would be read with the wrong codec.
7. **The default stays Delta002 with batch LZ4.** A later switch would not change the format, so a patch release can do it.

## Options considered

- **Bitmap and dictionary at the packet start.** Rejected: needs the whole packet in memory first, delays every row, and
  loses more in a crash.
- **Two codecs or flags for F4 and F6.** Rejected: both need the same per-packet state, and separate switches would give
  four combinations to test in five languages. Price: F4 and F6 are built one after the other, not in parallel.
- **Order of activation.** Rejected after measuring: 2.1 % larger with LZ4 on one file; with the fixed order no recording got larger.
- **A count byte in every row.** Rejected after measuring: up to 2.3 % larger on narrow files.
- **A marker bit in every row.** Rejected: when all columns are active it can cost a whole byte, +14.7 % for two DOUBLE columns, +100 % for eight BOOL (architecture review).
- **A dictionary that skips strings that do not fit and goes on.** Rejected: harder to test than closing it for good.
- **Limits per column only.** Rejected: 65,535 string columns could hold 4 GiB, and a stream file never resets.
- **Separate fields for "literal or entry" and the length.** Rejected: one number with the choice in its lowest bit is shorter and one field less.
- **Dictionaries for numbers.** Rejected: no measurement asks for it.

## Consequences

- Measured on six recordings and all 15 benchmark profiles: never larger without compression; with LZ4 HC at most +0.4 %. Recordings: raw 0 to −33 %,
  LZ4 HC 0 to −6.4 %. Profiles with repeated strings: raw −35 to −78 %, LZ4 HC −5 to −68 %.
- Constant work per row, crash behaviour, `flush()` and repair are those of Delta002.
- After a row that could not be decoded, the rest of the packet is invalid. `Reader` enforces that for all codecs with state (design document, invariant 7).
- A stream file never crosses a packet boundary, so the state lives as long as the file. The dictionary limits bound the
  memory. A column that was active once stays active.
- Both parts must be complete at rc.1. A dictionary cannot be added to Delta003 after the freeze.
- Speed against Delta002 (package 2.2, codec alone): wide recordings encode about twice as fast and decode 24–42 % faster. Some narrow rows are 1–10 ns slower,
  and `LayoutStatic` with very many BOOL columns decodes at half the speed. Numbers: `docs/design/1.6.0/changes/2.2.md`.
