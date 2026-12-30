# port15 The bugfixes of 1.5.28

Everything in `CHANGELOG.md`, [1.5.28], holds for 1.6 too, with these differences.

### Interrupted and damaged files

The owner's rule (`PLAN.md`), for every reader and tool, in every language:

- A file that simply ends opens, delivers its complete rows and ends without an error. `Reader::hasFooter()` tells whether the writer
  reached `close()`. Zero bytes behind the last complete packet or row are padding.
- A packet, row or footer that is all there but wrong is an error, also at the end of a file without footer. `readNext()` reports a
  damaged footer when it gets there; up to 2.1 it ignored it. A row or packet that is filled up with zero bytes is all there, and wrong.

`include/bcsv/codec_file/file_end.h` decides this, once, where reading stops: `fileEndsInPacket()`, `fileEndsInRow()` and `packetsEndAt()`.
The file codecs call it, `ReaderDirectAccess`, `scanStreamRows()`, `convertFile()` and `bcsvRepair` as well. `walkCutPacket()` in `packet_scan.h` reads
the rows of a cut packet for the last three. In 1.6 the rules also cover footers with metadata, and the last unit of a file whose size is damaged, if its checksum shows that it is all there
(`wholeDespiteItsSize()`: rows of stream files, packets of the batch codecs, end markers).

What the format does not let anyone detect, in a file without a footer:

- In the last `packet` or `packet_lz4` packet, a wrong row length that points behind the end of the file, with nothing valid behind it, looks like a cut row.
- The rows of a cut `packet` or `packet_lz4` packet have no checksum yet, so changed values in them are delivered. That includes a row that zero bytes have filled up.
- Zero bytes behind a row of a zero-order-hold file are repeats of that row.
- A changed byte in a footer that is itself cut, unless its structure or the checksum of its metadata is wrong.

`convertFile()` took an end marker 12 bytes in front of the end for the sign of a complete packet. A value of -1 there is the same, so it refused intact interrupted recordings. It
does not look for the marker any more.

`Reader.count_rows()` and `bcsv_to_parquet()` of pybcsv and `BcsvPlayer` in Unity no longer take the packets before the damage for the whole file: they fail.

### Where 1.6 had fixed the same defect

| Defect | Kept |
|---|---|
| `bcsvRepair --in-place` without `--backup` | 1.6 (2.1). Added from 1.5.28: an uncompressed flat file of 1.5 proves by its first row that zero bytes behind it are no rows; a complete batch packet whose size is damaged is not a cut one; a cut packet in front of a valid footer is damage; rows that a valid footer counts are never dropped, readable by index or not |
| row of length 0 without zero-order hold | 1.5.28: `read(index)` still delivers the rows before it |
| `Writer::open()` that is refused | 1.5.28: no new file is left behind, and the codecs are set up before the disk is touched; metadata stays for the next attempt as in 2.1 |
| C# and Unity `Next()`, `ReadNext()` | 1.6 (0.5): they throw. Added: rows of a sampler end with a new expression |
| CSV integer below the INT64 range, creation times after 2262, tolerance and infinity | 1.6. Added: NaN equals NaN in `bcsvValidate --compare` |
| undefined flag bits | 1.6: `Writer::open()` refuses them, 1.5.28 drops them |

`Row::get(index, integer)` also refuses NaN, infinity and values out of range from the small float types.
