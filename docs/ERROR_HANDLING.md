# BCSV Error Handling

## Quick Reference

| Component | Method | Returns | Error Access |
|-----------|--------|---------|--------------|
| **Reader** | `open(filepath)` | `bool` | `getErrorMsg()` |
| **Reader** | `readNext()` | `bool` | False at EOF; with a non-empty `getErrorMsg()`, rows are missing. Throws on damaged data |
| **Writer** | `open(filepath, overwrite)` | `bool` | `getErrorMsg()` |
| **Writer** | `writeRow()`, `write(row)`, `flush()`, `close()` | `void` | Throw `std::runtime_error` |
| **Row** | `get<T>(index)` | `T` or throws | Exceptions only |

### Error Philosophy

- **Opening and reading**: Return `bool`, use `getErrorMsg()` for details
- **Writing**: `writeRow()`, `write()`, `flush()` and `close()` throw. Call `close()`
  yourself: it writes the last packet and the footer, so a full disk often shows
  only there, and the destructor cannot report it
- **Programming Errors**: Throw exceptions (`std::out_of_range`, `std::runtime_error`,
  `std::logic_error`)

---

### 1. Reader

```cpp
// File access errors
if (!reader.open("data.bcsv")) {
    // Possible errors:
    // - "Error: File does not exist: <path>"
    // - "Error: Path is not a regular file: <path>"
    // - "Error: No read permission for file: <path>"
    // - "Error: Cannot open file for reading: <path>"
    std::cerr << reader.getErrorMsg() << "\n";
}

// Format/layout errors
if (!reader.open("data.bcsv")) {
    // Version problems start with "Error: Incompatible file version: ...":
    // - "... X.Y (Expected: A.B or earlier). The file was written by ..."
    // - "... the file was written by bcsv 1.0 or 1.1, ..."
    //   (checked first: nothing else of such a file is looked at)
    // Everything else starts with "Error: Failed to read file header: ...":
    // - "Invalid magic number in BCSV header: this is not a BCSV file"
    // - "Column type mismatch at index N. ..." or "Column count mismatch. ..." (static layout)
    // - "Header checksum failed: ...", "Invalid SCHEMA section: ..." or
    //   "Invalid METADATA section: ..." (damaged header)
    std::cerr << reader.getErrorMsg() << "\n";
}

// End of data
while (reader.readNext()) {
    // Process rows...
}
// readNext() returned false: the end of the file if getErrorMsg() is empty,
// otherwise rows are missing
```

#### Interrupted and damaged files

**Interrupted files are not an error.** If the writer never reached `close()`, the file
has no footer and may end inside a packet or row. It opens like any other file, and
`readNext()` returns false behind the last complete row, with an empty `getErrorMsg()`;
`ReaderDirectAccess` counts and indexes the same rows with one walk through the file.
Zero bytes behind the last complete packet (in stream mode: row), as a power loss can
leave them, are such an end too. *Damage* is an error: a packet, row or footer that is all
there but does not match its checksum or is malformed, an incomplete one with valid data
behind it, and zero bytes where the end marker of a packet should be. (Zero-order-hold
files cannot tell the last from repeated rows.) So are missing or doubled packets: each
packet says which row it starts with, and `readNext()` throws at the end of the data if
the footer says that there are more rows.
Whether a file is complete is a separate question: `bcsvValidate` answers it. Only a
complete file has a checksum over the whole of it, so whoever relies on BCSV for
integrity has to validate.

In a file **without a footer** some changes cannot be detected, by any reader:

- the rows of a cut `packet` or `packet_lz4` packet have no checksum yet, so changed
  values in them are delivered; and in the last packet, a wrong row length that points
  behind the end of the file looks like a cut row;
- in a zero-order-hold file, zero bytes behind a row are repeats of that row;
- a changed byte in a footer that is itself cut, unless its structure or the checksum
  of its metadata is wrong.

`readNext()` throws on damaged data. Rows are coded against the rows before them, so
a program that goes on after the exception gets an exception for every further row
until the next packet starts, never a wrong value; if the data ends first, `readNext()`
returns false with an error message. In stream mode there are no packets:
the rest of the file is lost, except with the flat row codec at compression level 0,
where each row stands alone. A batch packet that does not match its checksum or has no
end marker also ends the reading: one exception, then false with an error message.
`ReaderDirectAccess::read(index)` recovers by itself.

`readNext()` cannot continue after `read(index)` has loaded a packet (both use one
stream): it returns false with an error message. Open the file again, or read on by index.

A damaged file *header* is refused at `open()`; files of 1.6 have a header checksum.

### 2. Writer

```cpp
// File creation errors
if (!writer.open("output.bcsv", /*overwrite=*/false)) {
    // Possible errors:
    // - "Warning: File already exists: <path>. Use overwrite=true to replace it."
    // - "Error: No write permission for directory: <path>"
    // - "Error: Cannot open file for writing: <path>"
    // - "Error opening file: Invalid file flags 0x....: ..." and other settings that no file can have
    std::cerr << writer.getErrorMsg() << "\n";
}
// Nothing is open now. Metadata that was set for the file is kept for the next open(); close() forgets it.

// Double-open prevention
if (!writer.open("another.bcsv")) {
    // Error: "Warning: File is already open: <path>"
    std::cerr << writer.getErrorMsg() << "\n";
}

// Write operation errors
try {
    writer.row().set(0, value);
    writer.writeRow();
    writer.close();
} catch (const std::exception& ex) {
    // Row too long, compression or I/O errors
    std::cerr << ex.what() << "\n";
}
```

After `writeRow()` failed on a row, `isPoisoned()` is true and further rows are refused
until `flush()` starts a new packet. Stream-mode files have no packets: close the writer.

`setMetadata()`, `setFooterMetadata()` and `setCreationTime()` throw: `std::logic_error`
if it is too late or the file has no footer, `std::invalid_argument` for metadata that
a file cannot hold. `convertFile()` throws for every failure and leaves no output.

### 3. Static Interface Validation

**Layout mismatches detected at open():**

```cpp
// Write with one layout
using WriteLayout = bcsv::LayoutStatic<int32_t, float>;

// Try to read with different layout
using ReadLayout = bcsv::LayoutStatic<int32_t, std::string>;  // ❌ Type mismatch

bcsv::Reader<ReadLayout> reader;
if (!reader.open("data.bcsv")) {
    // Error: "Error: Failed to read file header: Column type mismatch at index 1.
    //         Static layout expects string, but binary has float"
    std::cerr << reader.getErrorMsg() << "\n";
}
```

A reader with a flexible `Layout` takes the layout of the file.

### 4. Exceptions for Logic Errors

**Row access throws exceptions for programming errors:**

```cpp
try {
    // Index out of bounds (programming error)
    auto value = reader.row().get<double>(999);
    // Throws: std::out_of_range
    
    // Type mismatch (programming error)
    auto str = reader.row().get<std::string>(0);  // Column 0 is actually int32_t
    // Throws: std::runtime_error
    
} catch (const std::out_of_range& e) {
    std::cerr << "Column index error: " << e.what() << "\n";
} catch (const std::runtime_error& e) {
    std::cerr << "Type mismatch: " << e.what() << "\n";
}
```

**Layout mutation while codec is active:**

Structural mutations (`addColumn`, `removeColumn`, `setColumnType`,
`setColumns`, `clear`) on a `Layout` that is currently referenced by a codec
(via `LayoutGuard`) throw `std::logic_error`.  Close the Writer/Reader first,
or destroy the codec, before modifying the layout.

### 5. C API Error Channel

No exception ever escapes the `extern "C"` surface — every call is wrapped,
and errors travel through a thread-local channel:
`bcsv_last_error()` (string, empty when clean) / `bcsv_clear_last_error()`.

- **Row accessors are a fresh channel per call** (1.5.20, ADR-0006):
  `bcsv_row_get_*`, `bcsv_row_try_get_*` and `bcsv_row_set_*` leave the
  channel describing THAT call (getters clear before the access, setters
  clear after a successful write), so after any such call a non-empty
  `bcsv_last_error()` is a fresh one. Hosts may check-after-call without
  an explicit clear. A wrong-typed or out-of-range cell read yields the
  documented fallback value (plain getter) or `false` (`try_get_*` twin) and
  an error string — never a misread of the cell bytes.
- **Lifecycle calls report refusals**: `*_destroy` on a handle it does not
  own (double destroy, foreign pointer) is a logged no-op; `bcsv_shutdown()`
  swallows every failure and is idempotent (ADR-0006).
- **Writer/Reader objects keep their own `getErrorMsg()`** as in C++; the C
  wrappers surface it into the channel where the call itself failed. The one
  lean exception is `bcsv_reader_next`: a row that was read does not touch the
  channel. The end of the file clears it, and the reader's own message, so a
  loop that ends with an empty `bcsv_last_error()` has read everything.
  `bcsv_sampler_next` clears both on every row and at the end of the data.
  `false` with an error text is never the end of the data.
- **`bcsv_writer_close` returns nothing but can fail**: it writes the last packet
  and the footer. Check `bcsv_last_error()` after it (empty: the file is
  complete), before any other call. The C# and Unity `BcsvWriter.Close()` do that
  and throw `BcsvException`; their `Dispose()` stays silent.

### 6. Python, C# and Unity

pybcsv raises `RuntimeError` when a file cannot be opened or read, and `ValueError` or
`TypeError` for a value that a column cannot hold. C# and Unity throw `BcsvException`;
`TryOpen()` and `Read(index)` return `false` and set `ErrorMessage`.

---

## Diagnostic output

The C++ library writes diagnostics to stderr when `DEBUG_OUTPUTS` in
`include/bcsv/definitions.h` is true, which it is in builds without `NDEBUG`.
`getErrorMsg()` works either way.

Tests: [tests/error_handling_test.cpp](../tests/error_handling_test.cpp).
