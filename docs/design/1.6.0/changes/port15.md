# port15 The bugfixes of 1.5.28

Everything in `CHANGELOG.md`, [1.5.28], holds for 1.6 too, with these differences.

### Interrupted files

A file without a footer that ends anywhere opens with every reader and tool, in every language, delivers its complete rows and ends
without an error. `Reader::hasFooter()` tells whether the writer reached `close()`. The rules are in `docs/ERROR_HANDLING.md`. Also for
`packet_zstd_batch`, Delta003 and files of 1.6 with footer metadata.

**Interrupted or damaged** is decided in one place: `detail::validDataFollows()` in `include/bcsv/codec_file/packet_scan.h`. A file
with a valid footer needs no call: what cannot be read there is damaged. Used by `Reader`, `ReaderDirectAccess` and `bcsvRepair`; `convertFile()` (2.4) should call it as well.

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
