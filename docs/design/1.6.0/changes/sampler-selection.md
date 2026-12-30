# Sampler: expressions set after `next()`

## The bug in 1.5

A `Sampler` that has already delivered rows gives **wrong data without an error** when an expression is set on it
again. This affects all 1.5 releases, in C++, C, Python and C#.

- A new selection could keep delivering the row of the previous one. Rows `[i, 10 i]`: after
  `X[0][1], X[0][0]`, a change to `X[0][*]` returned `[10, 1]` instead of `[2, 20]`.
- A selection with a different number of columns kept the old columns, or failed with "column index out of range".
- A conditional that removes a look-behind or look-ahead, combined with a selection that copies all columns
  (`X[0][*]`), could keep delivering one old row.
- After an expression that does not compile, the old output row or the old window stayed in use.

**Workaround in 1.5:** do not set expressions on a used `Sampler`; create a new one.

## Behaviour in 1.6

- `setSelection()` and `setConditional()` discard the current row. Until the next `next()` that returns true,
  `sourceRowPos()` is 0, `row()` is not valid, and Python's `Sampler.row()` raises "No current row".
- An expression that does not compile is removed: the Sampler continues without a conditional or selection.
- A look-behind or look-ahead window starts again at the reader's position. Rows the Sampler had already read as
  look-ahead are not delivered (unchanged from 1.5). If every row matters, set both expressions before the first
  `next()`.
- `setMode()` keeps the window, as before.
