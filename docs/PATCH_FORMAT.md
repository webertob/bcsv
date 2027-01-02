# BCSV patch files

A patch (`.bcsvpatch`) says how to get from one BCSV file to another. `bcsvCompare --diff --format patch` writes it and
`bcsvPatch` applies it. It is an ordinary BCSV 1.6 file ([FORMAT.md](FORMAT.md)), so every program of 1.6 can read it.

## Rows

A unified diff as a table. Two columns come first, then those of the data, with their names and types:

| Column | Type | |
|---|---|---|
| `patch.op` | STRING | `" "`: the row is in both files; `"-"`: only in the old one; `"+"`: only in the new one |
| `patch.row` | UINT64 | its number, from 0: in the old file for `" "` and `"-"`, in the new one for `"+"` |

Rows are in the order of the files. Where rows are replaced, a `"-"` row comes before the `"+"` row in its place. Equal rows
are context: at least one before and after each place, if there is one. A patch that changes only metadata has no rows.

## Header metadata

| Key | Type | |
|---|---|---|
| `patch.version` | UINT64 | 1 |
| `patch.base_rows`, `patch.new_rows` | UINT64 | number of rows of the old and of the new file |
| `patch.-header.<key>`, `patch.+header.<key>` | that of the value | old and new value of a changed entry; one of them is missing if the entry was added or removed |
| `patch.-footer.<key>`, `patch.+footer.<key>` | " | the same for the footer |
| `patch.-creation_time`, `patch.+creation_time` | UINT64 | only if they differ |

## Rules

- A writer sets the creation time of the patch to 0: the same two files give the same bytes.
- Both files have the same columns. Their encoding is not part of the patch.
- Applying it, a program checks the columns, the number of rows, every row with `" "` or `"-"` bit by bit, and every old
  metadata value. If one does not fit, it writes nothing.
- Undoing it is applying it with `+` and `-` exchanged.
- A patch without a valid footer is incomplete: reject it.
