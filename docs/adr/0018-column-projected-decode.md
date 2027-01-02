# ADR-0018: Column-projected Delta002 decode for selected columns

**Status:** Accepted
**Date:** 2027-01-01
**Features:** WP10 (1.6.1), narrow slice of E6

## Context

`pybcsv.read_to_arrow(filename, columns=...)`, and through it
`read_dataframe(columns=...)`, decoded every column of every row and then kept
the selected ones. On a 10-minute `ec_repo` recording (315 columns) the prototype
measured `read_dataframe(4 columns)` 0.256 s → 0.18 s when the Delta002 decoder
skipped unselected columns (1.5.22: 0.416 s); with 64 columns 0.354 s → 0.294 s.

A general E6 sparse-column API is deferred: real I/O savings need Packet002, and
Delta003's active-slot state and string dictionary need a separate design.

## Decision

1. Add an optional decode mask: `Reader::setDecodeMask(const std::vector<bool>&)`,
   called after `open()` and before the first `readNext()`. It is forwarded
   through `RowCodecDispatch` to `RowCodecDelta002::setDecodeMask()` for both
   `Layout` and `LayoutStatic`. The mask size must equal the column count
   (`std::invalid_argument`); an empty mask decodes every column.
2. On Delta002, a masked-out numeric column is skipped by its header length code
   (validated, payload bytes advanced, previous value and gradient state left
   untouched); a masked-out string column is skipped by its length prefix and
   payload; BOOL columns always decode. Masked columns keep stale values in
   `row()`. The mask is fixed for the stream.
3. Other row codecs (`flat`, `zoh`, `delta_sparse`) ignore the mask and decode
   every column, so results are identical and only the decode cost differs.
4. pybcsv `read_to_arrow(columns=...)` (and `read_dataframe(columns=...)`) sets
   the mask from the requested column indices after opening the file. There is no
   C, C# or Unity surface in 1.6.1.
5. No wire-format change and no I/O reduction: the packet is still read and
   decompressed whole.

## Options considered

- **Wait for E6 and Packet002.** Rejected for this narrow 20–30 % decode win that
  changes no file format and is invisible to existing outputs.
- **Mask the codec at construction or reopen with a projection.** Rejected: more
  API surface than one mask setter; streaming readers and republish paths would
  multiply.
- **Also skip BOOL columns or Delta003.** Deferred: BOOL cells are header bits
  shared with the row, and Delta003's active/idle state and string dictionary
  need a separate correctness design.

## Consequences

- Callers must set the mask before the first `readNext()` and may only read the
  selected columns; this is documented on `Reader::setDecodeMask` and in the
  pybcsv docstring.
- Selected outputs are identical to full decode. Tests compare masked and
  unmasked reads across all column types, packets, empty and unchanged strings,
  and verify that damaged skipped lengths are still reported.
- Other row codecs keep full decode (safe fallback); `Layout` and `LayoutStatic`
  both skip.
- Reading without a mask costs nothing extra: whether there is one is decided once
  per row, by a template parameter of the decoder. A check per column in its inner
  loop made all reading of delta files 8 to 27 % slower.
- General E6 stays in `ToDo.md`: I/O savings and a public projection API belong
  with Packet002 / 1.7.
