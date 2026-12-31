# ADR-0010: Footer metadata behind a second start magic

**Status:** Accepted
**Date:** 2026-12-29
**Features:** F1, F3

## Context

Some metadata is known only when the file is closed. The 24-byte trailer at EOF−24 is the fixed anchor of every reader.

## Decision

- A footer with metadata starts with `BID2`, followed by one METADATA section, then the index entries and the unchanged
  trailer. A footer without metadata stays `BIDX`, byte for byte as in 1.5.
- The section comes before the entries. It knows its own length, so the entry count still follows from the remaining size.
- `Reader::open()` reads and verifies the whole footer once, before the file codec starts to use the stream. `ReaderDirectAccess` uses the same result.
- A missing or damaged footer does not stop sequential reading: `open()` succeeds, `hasFooter()` is false, `footerMetadata()` is empty. A footer that is all there but wrong is damage: `readNext()` reports it at the
  end of the data.
- `NO_FILE_INDEX` keeps writing a footer without entries. The documentation is corrected, not the behaviour.
- Stream files have no footer and therefore no footer metadata.

## Options considered

- **A header flag that announces footer metadata.** Rejected: the header is written before anybody knows.
- **A generic list of footer sections.** Rejected: there is one section today. A later minor can add another magic.
- **Compressing the index.** Rejected in the brief: 0.00027 % gain.
- **Reading only the trailer and the metadata at `open()`.** Rejected: `hasFooter()` could be true for a footer that `ReaderDirectAccess` refuses, and it needs a second
  reading path. The full read costs 1.3–3.6 µs.

## Consequences

- Everything that recognises the end of the packets must accept both magics (`isFooterMagic()`).
- Footer metadata is lost if a writer crashes. Essential metadata belongs in the header.
