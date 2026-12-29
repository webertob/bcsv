# Independent architecture review: BCSV 1.6.0

**Reviewed:** `ARCHITECTURE.md` and ADRs 0008–0015 as of `9de783a` (unchanged in `f702cba`).
**Verdict: fix first.** The structure is sound, but three points of the wire format must be settled before packages
1.0, 1.1 and 2.2 build on them. All three are changes to the text and a few lines of code, not a redesign.

"Measured" means run for this review, with own prototypes written from the documents only. They are in
`<scratch>/archreview/` (`sec.h`, `craft.cpp`, `zs.cpp`, `d3.h`, `d3t.cpp`, `bomb.cpp`, `dict.cpp`,
`water.cpp`, `cont.cpp`). Old programs were built from `git archive` of v1.5.5, v1.5.13 and v1.5.25; 1.5.26 is `tmp/wt/baseline`.
"By reading" means concluded from the code and not run.

## 1. Blockers

### B1. The carrier header does not meet "old tools must not destroy 1.6 files", and a simpler header does

The carriers do what the design claims: version text in 1.5.25 and 1.5.26, and no damage by `bcsvRepair` 1.5.25 to 60 of 60
files with LZ4 packets (31 of 60 without guards). But they protect only the header. `bcsvRepair --in-place` up to 1.5.25 on **healthy** files:

| Healthy 1.6 file, carrier header | Result with 1.5.25 (measured) |
|---|---|
| zstd, one packet, 300 rows | 19711 → 284 bytes, **all rows lost**, exit code 0 |
| zstd, several packets, 5000 rows | 4764 rows left |
| LZ4 or uncompressed, footer metadata (`BID2`) | footer metadata removed, exit code 0 |

1.5.26 came out today, so practically every installed repair tool is one of these. The design mentions both cases as a "known
limit" and a "consequence"; they contradict the requirement. ADR-0008 also misses the simplest alternative: **a new file magic**.

```
file := magic' fixed(20) ( schema_block(N) | section(SCHEMA) ) [ section(METADATA) ] packets footer
```

`column_count` is always the real count; one flag says whether the schema is a section, one whether metadata follows.

| | Carriers (design) | **New magic for every 1.6 file** | `column_count = 0`, then sections | Sections after the plain schema (brief) |
|---|---|---|---|---|
| `bcsvRepair` ≤ 1.5.25, LZ4 | rows kept | refuses, file unchanged | all rows lost | all rows lost |
| same, zstd | **last packet or all rows lost** | refuses, unchanged | all rows lost (by reading) | all rows lost (by reading) |
| same, footer metadata | **lost** | refuses, unchanged | lost | lost |
| Text in 1.5.17–1.5.26 readers | version text | **`Invalid magic number in BCSV header`** | version text | version text |
| Text in older readers (1.5.5, 1.5.13 run) | generic | generic, the same | generic | generic |
| 1.5 `LayoutStatic` reader | `Column count mismatch` | `Invalid magic number` | `Column count mismatch` (by reading) | version text if the layout fits (by reading) |
| Compresses the types | yes | yes | yes | no |
| To explain | carriers, guards, chunks, two meanings of `column_count`, rule (b) of A§3.1, invariant 2 | "1.6 files start with other bytes" | little | little |

All cells without a note were measured; the LZ4 row also with uncompressed packets.

*What the new magic gives up:* the version text in 1.5.17–1.5.26 readers, which the brief asks for. The user sees a refusal with a
misleading reason. 1.5.27 can fix that from now on: check the new magic first and print the version text. That is a few lines,
and it also answers open question O2 of the plan, because it happens before the column count is compared.

*What the carriers give up:* rows and footer metadata when an old repair tool runs. No later release can repair that.

**Recommendation: new magic.** A wrong error text costs minutes, lost rows are gone. It also removes about 35 lines of code, the tests
for K > 1 and for whitespace, and the hardest concept of the design. Do not use `BCS2`, which is reserved for 2.0. Do not
combine both mechanisms (magic only for zstd): that is the most complex variant and still loses footer metadata.
**This is the owner's decision.** If the version text matters more, keep the carriers as designed. They work; then state
in the requirements that old repair tools destroy zstd files and footer metadata.

### B2. Metadata front coding is a decompression bomb

A§4.1 limits a section to 8 MiB raw and a key to 1024 bytes, but not the size of the *expanded* keys. An entry of 6 bytes can stand for a
1000-byte key.

Measured: a valid section of **78,705 bytes** on disk (8 MiB raw, 1,395,890 entries, keys of 1003 bytes) needs **1478 MiB** in
the container of A§7.2. `Reader::open()` decodes it, so opening is enough, in every language. It passes every check of A§3.2 and A§4.1 and breaks invariant 5.

**Change:** count key bytes after expansion plus value bytes while decoding, and reject the section when the sum exceeds the cap. Apply the
same rule in the setters. Check that the cap still fits 65,535 columns with several attributes: three attributes with keys of about 25 bytes are 5 MB of
keys. A separate cap of 32 MiB for the expanded size leaves room. The number must be fixed before the freeze, because raising it later breaks Rule C.

### B3. The Delta003 text allows two incompatible codecs, and its header bit makes narrow files larger

1. **Dictionary limit.** A§6.2: a literal is added "if that *then* has at most 4096 entries and 65536 bytes", so a short string still fits after a
   long one was refused. ADR-0012: the dictionary "*stops growing*". With one reading on each side, a sequence of two 60,000-byte strings and four short
   ones already produces rows that the other side rejects (measured). *Change:* one rule in both documents. "Stops at the first literal that does not fit" is easier to test.
2. **Marker bit.** "Never worse than Delta002" is wrong. The bit costs a whole byte per row whenever the other head bits fill their bytes. Against the same codec
   without the bit, uncompressed (measured):

   | Columns, all changing | As designed | Marker only while a slot is idle |
   |---|---|---|
   | 2 × DOUBLE | +14.7 % | 0 |
   | 4 × INT16 | +20.7 % | 0 |
   | 8 × BOOL | +100 % | 0 |

   *Change:* "The marker bit exists only while at least one slot is idle." One condition on each side, my prototype round-trips with it. A literal string of
   64 bytes or more still costs one byte more than in Delta002; correct the sentence.
3. **Dictionary memory.** The limit is per column, so the total is not bounded in a useful way: 65,535 string columns × 64 KiB = 4 GiB of text, and stream files never reset. Measured on
   the decoder: 2000 string columns, 32 MiB raw, 164 KiB as LZ4 give 8.2 million entries, 250 MiB as `std::string` objects alone. *Change:* add a limit
   for the whole codec, for example 65,536 entries and 4 MiB of text, and check its effect on the string profiles. It is part of the format.
4. **Missing rules.** Section 3 lists them. The two that change results are the gradient update and what the key row writes for code 0.

## 2. Should fix

**S1. After an exception, a reader delivers wrong values.** This is an existing bug in 1.5.26 that Delta003 makes worse.

- *Sequential:* one flipped bit in a stream file with Delta002. `readNext()` throws for that row; the next calls succeed with 11007, 20007, … instead of
  16007, 25007, … (measured). With Delta003 the reader also misses activations and dictionary entries.
- *Direct access:* `read(1)` good, `read(2)` fails in the middle of the row, `read(1)` again returns success with a = 20000 instead of 1000 (measured; needs a malformed
  row with a valid checksum). `deserializeCachedRow()` keeps its watermark.

F8 tells C# callers to catch the exception, so more programs will continue after one. *Change:* new invariant "after a failed row the decoder is
invalid until the next packet starts". `Reader` keeps a flag like `write_poisoned_`; `deserializeCachedRow()` sets `cached_decode_pos_ = SIZE_MAX` before
decoding. Consider the fix for 1.5.27.

**S2. Invariant 6 and package 2.2 contradict each other.** "A row codec that throws after changing its state must poison the writer", but A§6.2 and A§10 say `writer.hpp` does not change.
Today an exception from `serialize()` leaves `write_poisoned_` false (by reading, `writeRow()`). Delta003 allocates for dictionary and activation, so `bad_alloc` in mid-row is possible.
*Change:* set the flag before `serialize()` and clear it afterwards; assign that line to 1.0.

**S3. zstd does have an expansion limit.** A§6.3 says it has none, so a file of 100 bytes may request 1 GiB, against invariant 5. A zstd block yields at most 128 KiB and takes at
least 4 bytes. *Change:* `maxExpanded(c) = (c / 4 + 1) * 128 KiB`. It held in both cases tried: 1 MiB of zeros → 49 bytes, 128 MiB → 4114 bytes (ratio 32,624). Also say that decompression is one call into a buffer of
the declared size, so that a hostile window size allocates nothing, and that exactly one frame is accepted.

**S4. Damaged footer metadata is not specified.** If the `METADATA` section of a footer has a wrong checksum, does `open()` fail? The rows are fine. And `readMetadata()` does not check the `EIDX`
checksum, so `hasFooter()` can be true for a footer that `ReaderDirectAccess` calls invalid. *Change:* `open()` succeeds, `footerMetadata()` is empty, `hasFooter()` is false,
and the error text says why; `hasFooter()` means the whole footer was verified.

**S5. Flag combinations.** Nothing says what a reader does with `DELTA_SPARSE | DELTA_ENCODING`, `ZSTD_COMPRESS` without `BATCH_COMPRESS` or with level 0, or an unknown bit in a 1.6 file. *Change:* one function
`validateFlags(minor, flags, level)` that throws, called by `FileHeader::readFromBinary()`. Related: the 1.5 writer passes unknown bits through. A 1.5.26 file opened with `0xE8` stores `0xF8` (measured), and
`rewriteFile()` would restamp it as 1.6, where these bits select other codecs. It must clear bits 5–15 of files older than 1.6.

**S6. Reserved keys cannot be copied by an older patch release.** `set()` rejects unregistered `bcsv.*` keys, but "a later patch release can register more". Then 1.6.0 cannot copy
a 1.6.1 file key by key: `bcsvSampler` renumbers, pybcsv goes through a `dict`. *Change:* a member `Metadata::remapColumns(map)` that works on the stored entries, and setters that accept unknown `bcsv.*` keys which come
from a file. Also define: is the registered type enforced, is `<i>` checked against the column count, is `bcsv.col.007.unit` valid?

**S7. `rewriteFile()` and stream files.** Step 1 refuses a file without a footer unless `salvage` is set; step 3 handles stream files, which never have one. *Change:* exempt them, and say
that a cut last row is copied as it is.

**S8. "Nothing is allocated before step 5" cannot be true with the given signature.** `decodeSection()` takes a span, so the caller has already read the bytes. For a footer that size comes from
`start_offset`, up to the file size. *Change:* read the 12-byte section head first, check it, then read `stored_size + 8`. For the header, compare the declared size with the rest of the file before the
buffer of up to 16 MiB is allocated.

**S9. The format needs one permanent home.** The ADRs alone are not enough to write a decoder: ADR-0008 refers to the design document, ADR-0012 has no cell grammar, and A§6.2 refers to
Delta002, whose rules are in code. *Change:* `docs/FORMAT.md` with the full grammar and one hex example each for a section, a metadata payload and three Delta003 rows. Use the examples as test vectors.

## 3. Ambiguities found while writing the prototypes

Sections and metadata could be decoded from the text (round trip of `sec.h`). Delta003 needed knowledge of the Delta002 source.

| Where | Open point | Proposed rule |
|---|---|---|
| A§6.2 | Gradient after a cell | code 0 → 0; code 1 → unchanged; code ≥ 2 → new − previous (float: IEEE subtraction in the column's type) |
| A§6.2 | Key row, code 0 | The decoder writes 0 or the empty string into the row; it may hold an older value |
| A§6.2 | Key row, code 1 | Reject for numbers |
| A§6.2 | Predicted NaN | The encoder never uses code 1 then, as in Delta002 |
| A§6.2 | String length | Reject > 65,535; every other path does |
| A§6.2 | Bytes after the payload; padding bits ≠ 0 | Reject. Uncompressed packets are decoded before their checksum is checked, so these checks find damage early |
| A§6.2 | Literal that is already in the dictionary | Decoder appends it again; the encoder must use the reference |
| A§3.3 | Chunks before the last | Must be full (only if carriers stay); "the last one is shorter" → "at most as long" |
| A§4.1 | Longer `vle` or integer encodings than needed; BOOL byte > 1; `count` = 0 | Reject, so that equal metadata always has equal bytes |

## 4. Consider

- **C1. C API.** Getters take an index, setters a key; `bcsv_metadata_find()` connects them. Acceptable, but document it. `bcsv_reader_metadata()` returns a handle the caller must free, while `bcsv_reader_layout()` and `bcsv_reader_row()` return borrowed ones. A name such as
  `bcsv_reader_copy_metadata()` prevents leaks.
- **C2. One writer constructor.** `bcsv_writer_create_delta_sparse` is the fourth function of its kind, and C# maps names to functions in a `switch`. `bcsv_writer_create_ex(layout, "delta_sparse")` keeps the
  names in one place for all languages.
- **C3. FP8 names.** One C pair `…_float8` serves two types that C++ calls `float8_e4m3` and `float8_e5m2`. Say in the header that the column type decides.
- **C4. Batch codec as a template.** The compressor is called once per packet, so a runtime parameter costs nothing and avoids a second instantiation of about 1000 lines. `packet_scan.h` calls the static `scanPacket()` and
  needs the choice too; A§2 does not list that file.
- **C5. Moving the Delta002 helpers** can change inlining; the code has several comments about such losses. Gate B1 covers it. If it fails, let Delta003 have its own helpers.
- **C6. Delete more.** `FileHeader::printBinaryLayout()` has no caller and uses the function that ADR-0011 removes.
- **C7. Copying codecs.** `RowCodecDispatch` copies codec objects. A dictionary index with `string_view` keys would point into the old object; use offsets.

## 5. Size and structure

- The four building blocks are the right cut. Section, metadata and `isFooterMagic()` each have several users; I found no layer without a purpose. "Flags select the codec", the gate inside
  `readFromBinary()` and the activation list instead of a bitmap are clear improvements over the brief.
- **F10 in size:** about 1.3 KB per file by the design's own figures. With the new magic it costs almost nothing beyond F1.
- **Budget:** F1, F5, F9 and the C# reduction are plausible (770 non-blank lines of `BcsvMetadata.cs` in both trees disappear). **Delta003 with 430 lines is optimistic.** My unoptimised prototype for one layout has 305 formatted lines without comments;
  the two Delta002 classes have 1487. Expect 550–650. The "+50 %: stop and report" rule covers it, but plan for it now.

## 6. Checked and found in order

- Constant-time writing: no packet is buffered. Work per row is O(columns) plus the bytes of changed strings; a reset costs the dictionary entries used.
- Direct access into a packet: `loadPacket()` and `deserializeCachedRow()` start at the key row, which codes every slot (by reading). `readNext()` after `read(i)` returns no rows in 1.5.26 (measured), so
  the shared `Row` object cannot leak idle values between the two paths.
- Delta003 prototype: 160,000 random rows of all 1.5 types round-trip; 15,000 damaged sequences under ASan and UBSan without a finding.
- Carriers with K = 2 and K = 123: rows kept by `bcsvRepair` 1.5.25, version text from 1.5.26.
- Footer grammar, minimum of 5 bytes per metadata entry, section caps and the order of the section checks.

**Not verified:** speed of Delta003; tuple offsets for `LayoutStatic`; the compression figures of A§3.3 and A§6.2; Windows and ARM; the vendored zstd build (I used the architect's generated file).

## 7. Order of the fixes

| Before | Settle |
|---|---|
| 1.0 | B1, S5 (both touch flags and header), S2 |
| 1.1 | B2, S6, S8 |
| 1.3 | S3, C4 |
| 2.2 | B3, section 3, S1 |
| 2.1, 2.4 | S4, S7 |
