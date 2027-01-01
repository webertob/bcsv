/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#ifndef BCSV_C_API_H
#define BCSV_C_API_H

#include <stddef.h>   // for size_t, NULL
#include <stdbool.h>  // for bool, true, false
#include <stdint.h>   // for uint8_t, int32_t, etc.

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Opaque handles
// ============================================================================
typedef void* bcsv_reader_t;
typedef void* bcsv_writer_t;
typedef void* bcsv_row_t;
typedef void* bcsv_layout_t;
typedef void* bcsv_csv_reader_t;
typedef void* bcsv_csv_writer_t;
typedef void* bcsv_sampler_t;
typedef void* bcsv_metadata_t;
typedef const void* const_bcsv_reader_t;
typedef const void* const_bcsv_writer_t;
typedef const void* const_bcsv_row_t;
typedef const void* const_bcsv_layout_t;
typedef const void* const_bcsv_csv_reader_t;
typedef const void* const_bcsv_csv_writer_t;
typedef const void* const_bcsv_sampler_t;
typedef const void* const_bcsv_metadata_t;

// ============================================================================
// Enums
// ============================================================================

// C passes any int as an enum. In C++ only an enum with a stated type can hold every int; for
// the others an invalid argument would be undefined behaviour before the library can refuse it.
#ifdef __cplusplus
#define BCSV_ENUM_INT : int
#else
#define BCSV_ENUM_INT
#endif

// Column type enum — must match bcsv::ColumnType!
typedef enum BCSV_ENUM_INT {
    BCSV_TYPE_BOOL   = 0,
    BCSV_TYPE_UINT8  = 1,
    BCSV_TYPE_UINT16 = 2,
    BCSV_TYPE_UINT32 = 3,
    BCSV_TYPE_UINT64 = 4,
    BCSV_TYPE_INT8   = 5,
    BCSV_TYPE_INT16  = 6,
    BCSV_TYPE_INT32  = 7,
    BCSV_TYPE_INT64  = 8,
    BCSV_TYPE_FLOAT  = 9,
    BCSV_TYPE_DOUBLE = 10,
    BCSV_TYPE_STRING = 11,
    // Since 1.6
    BCSV_TYPE_FLOAT16     = 12,  // IEEE binary16
    BCSV_TYPE_FLOAT8_E4M3 = 13,  // OCP 8-bit float without infinity
    BCSV_TYPE_FLOAT8_E5M2 = 14   // OCP 8-bit float with infinity
} bcsv_type_t;

// File flags — must match bcsv::FileFlags!
typedef enum BCSV_ENUM_INT {
    BCSV_FLAG_NONE            = 0,
    BCSV_FLAG_ZOH             = 1 << 0,  // Zero-order hold row codec
    BCSV_FLAG_NO_FILE_INDEX   = 1 << 1,  // No file index (sequential scan only)
    BCSV_FLAG_STREAM_MODE     = 1 << 2,  // Stream mode (no packets, no footer)
    BCSV_FLAG_BATCH_COMPRESS  = 1 << 3,  // Each packet is one compressed block
    BCSV_FLAG_DELTA_ENCODING  = 1 << 4,  // Delta + VLE row encoding
    // Since 1.6
    BCSV_FLAG_SCHEMA_SECTION  = 1 << 5,  // Column names and types are compressed (set by the writer)
    BCSV_FLAG_DELTA_SPARSE    = 1 << 6,  // Delta row encoding in which idle columns cost nothing
    BCSV_FLAG_ZSTD_COMPRESS   = 1 << 7,  // With BATCH_COMPRESS: zstd instead of LZ4
    BCSV_FLAG_HEADER_METADATA = 1 << 8   // The header has metadata (set by the writer)
} bcsv_file_flags_t;

// Sampler mode — must match bcsv::SamplerMode!
typedef enum BCSV_ENUM_INT {
    BCSV_SAMPLER_TRUNCATE = 0,  // Skip rows where window is incomplete at boundaries
    BCSV_SAMPLER_EXPAND   = 1,  // Clamp out-of-bounds references to edge row
} bcsv_sampler_mode_t;

// Type of a metadata value: the type code in the file. Since 1.6.
typedef enum BCSV_ENUM_INT {
    BCSV_META_NULL   = 0,
    BCSV_META_BOOL   = 1,
    BCSV_META_INT64  = 2,
    BCSV_META_UINT64 = 3,
    BCSV_META_DOUBLE = 4,
    BCSV_META_STRING = 5,  // UTF-8
    BCSV_META_JSON   = 6,  // UTF-8; stored as text, not parsed
    BCSV_META_BYTES  = 7
} bcsv_meta_type_t;

// Which programs can read the output of bcsv_convert_file. Since 1.6.
typedef enum BCSV_ENUM_INT {
    BCSV_FORMAT_1_6 = 0,  // bcsv 1.6 and later
    BCSV_FORMAT_1_5 = 1   // every program of bcsv 1.5, too
} bcsv_format_t;
#undef BCSV_ENUM_INT

// ============================================================================
// Visitor callback type
// ============================================================================
// Called once per column during bcsv_row_visit_const.
// col_index: column index (0-based)
// col_type:  bcsv_type_t of this column
// value:     pointer to the column value (bool*, uint8_t*, ..., const char* for STRING;
//            FLOAT16 and FLOAT8 as raw bits: uint16_t*, uint8_t*)
// user_data: opaque pointer passed through from bcsv_row_visit_const
typedef void (*bcsv_visit_callback_t)(size_t col_index, bcsv_type_t col_type,
                                       const void* value, void* user_data);

// ============================================================================
// Version API
// ============================================================================
const char*         bcsv_version        (void);                         // library version string, e.g. "1.5.0"
int                 bcsv_version_major  (void);                         // library major version
int                 bcsv_version_minor  (void);                         // library minor version
int                 bcsv_version_patch  (void);                         // library patch version

// ============================================================================
// Error API
// ============================================================================
const char*         bcsv_last_error     (void);                         // thread-local last error string (empty if no error)
void                bcsv_clear_last_error(void);                        // explicitly reset error state

// ============================================================================
// Lifecycle API
// ============================================================================
// Deterministic bulk teardown: closes every open writer, then destroys all
// handles created by this API (writers, csv writers, samplers, readers, rows,
// metadata, layouts) on the calling thread. Call once from the host's last exit hook —
// after quit callbacks, before the runtime starts tearing down — so file
// footers are written and natives freed while everything is alive. After the
// call any *_destroy — and any close/flush on a handle this API created — is
// a logged no-op, never a double free or an access through freed memory.
// Preconditions: process quiescent w.r.t. this API; do not use it to unwind
// partial state mid-run. See docs/ERROR_HANDLING.md and docs/adr/0006.
// Note on late destroys alone: a refused destroy is guaranteed no-op only
// while the handle's address stays unreclaimed; a double-destroy interleaved
// with new handle creation can claim the recycled address. Supported pattern:
// one owner per handle, plus bcsv_shutdown() at exit.
void                bcsv_shutdown       (void);

// ============================================================================
// Layout API
// ============================================================================
// Layouts define the schema (column names and types) of BCSV files.
// They can be shared between readers and writers, modified dynamically,
// cloned, compared for compatibility, and queried.
bcsv_layout_t   bcsv_layout_create          (void);
bcsv_layout_t   bcsv_layout_clone           (const_bcsv_layout_t layout);
void            bcsv_layout_destroy         (bcsv_layout_t layout);

bool            bcsv_layout_has_column      (const_bcsv_layout_t layout, const char* name);
size_t          bcsv_layout_column_count    (const_bcsv_layout_t layout);
size_t          bcsv_layout_column_index    (const_bcsv_layout_t layout, const char* name);
const char*     bcsv_layout_column_name     (const_bcsv_layout_t layout, size_t index); // NULL on bad handle/index
bcsv_type_t     bcsv_layout_column_type     (const_bcsv_layout_t layout, size_t index); // (bcsv_type_t)255 on bad handle/index

bool            bcsv_layout_set_column_name (bcsv_layout_t layout, size_t index, const char* name);
void            bcsv_layout_set_column_type (bcsv_layout_t layout, size_t index, bcsv_type_t type);
bool            bcsv_layout_add_column      (bcsv_layout_t layout, size_t index, const char* name, bcsv_type_t type);
void            bcsv_layout_remove_column   (bcsv_layout_t layout, size_t index);
void            bcsv_layout_clear           (bcsv_layout_t layout);
bool            bcsv_layout_is_compatible   (const_bcsv_layout_t layout1, const_bcsv_layout_t layout2);
void            bcsv_layout_assign          (bcsv_layout_t dest, const_bcsv_layout_t src); // self-assign is a no-op
size_t          bcsv_layout_column_count_by_type(const_bcsv_layout_t layout, bcsv_type_t type); // count columns of given type
const char*     bcsv_layout_to_string       (const_bcsv_layout_t layout);                       // debug string (thread-local buffer, valid until next call)

// ============================================================================
// Metadata API (since 1.6)
// ============================================================================
// Typed key/value pairs, sorted by key, for the header or the footer of a file.
// The caller owns every bcsv_metadata_t, also those that the bcsv_reader_copy_*
// functions return, and frees it with bcsv_metadata_destroy. It is independent of
// readers and writers: bcsv_writer_set_* and bcsv_convert_file copy it.
//
// Keys are 1 to 1024 bytes of UTF-8 without NUL. Keys that start with "bcsv." are
// reserved: column attributes are "bcsv.col.<index>.unit" and ".description" (STRING),
// ".index", ".volatile", ".monotonic", ".ordered" and ".source_nullable" (BOOL) and
// ".nulls_filled" (UINT64); provenance is "bcsv.provenance.source_path", ".source_sha256",
// ".converter" and ".null_policy" (STRING).
// The setters refuse other reserved keys and other types. A file of a newer release can
// have some: copy metadata as a whole, or with bcsv_metadata_select_columns, not key by key.
// All entries together have at most 32 MiB, where each counts 64 bytes and its key and value.
//
// Lengths are in bytes, without a final NUL. Pointers to keys and values are valid until the
// metadata is changed or destroyed. Entries are addressed by index, 0 to count - 1; adding or
// removing a key changes the index of others.
bcsv_metadata_t     bcsv_metadata_create        (void);                 // empty
void                bcsv_metadata_destroy       (bcsv_metadata_t metadata);
size_t              bcsv_metadata_count         (const_bcsv_metadata_t metadata);
size_t              bcsv_metadata_find          (const_bcsv_metadata_t metadata, const char* key, size_t key_len); // index, or SIZE_MAX if absent (no error)

const char*         bcsv_metadata_key           (const_bcsv_metadata_t metadata, size_t index, size_t* len); // NUL-terminated; len may be NULL; NULL on bad handle/index
bcsv_meta_type_t    bcsv_metadata_type          (const_bcsv_metadata_t metadata, size_t index);              // (bcsv_meta_type_t)255 on bad handle/index
// true + *out on success; false + bcsv_last_error() on a bad index or if the value has
// another type (*out untouched). There is no conversion, not even from INT64 to UINT64.
bool                bcsv_metadata_get_bool      (const_bcsv_metadata_t metadata, size_t index, bool*     out);
bool                bcsv_metadata_get_int64     (const_bcsv_metadata_t metadata, size_t index, int64_t*  out);
bool                bcsv_metadata_get_uint64    (const_bcsv_metadata_t metadata, size_t index, uint64_t* out);
bool                bcsv_metadata_get_double    (const_bcsv_metadata_t metadata, size_t index, double*   out);
// STRING, JSON and BYTES; NULL only on error (*len untouched), also not for an empty value.
// STRING and JSON end with a NUL that *len does not count, but can contain others.
const void*         bcsv_metadata_get_data      (const_bcsv_metadata_t metadata, size_t index, size_t* len);

// Add or replace; the arguments are copied. False + bcsv_last_error() if a file cannot
// hold the key or value; the metadata is then unchanged.
bool                bcsv_metadata_set_null      (bcsv_metadata_t metadata, const char* key, size_t key_len);
bool                bcsv_metadata_set_bool      (bcsv_metadata_t metadata, const char* key, size_t key_len, bool     value);
bool                bcsv_metadata_set_int64     (bcsv_metadata_t metadata, const char* key, size_t key_len, int64_t  value);
bool                bcsv_metadata_set_uint64    (bcsv_metadata_t metadata, const char* key, size_t key_len, uint64_t value);
bool                bcsv_metadata_set_double    (bcsv_metadata_t metadata, const char* key, size_t key_len, double   value);
// type: BCSV_META_STRING, BCSV_META_JSON or BCSV_META_BYTES. data may be NULL if len is 0.
bool                bcsv_metadata_set_data      (bcsv_metadata_t metadata, const char* key, size_t key_len,
                                                 bcsv_meta_type_t type, const void* data, size_t len);
bool                bcsv_metadata_remove        (bcsv_metadata_t metadata, const char* key, size_t key_len); // false if absent (no error)

// For a file with other columns: afterwards column k has the attributes that column
// sources[k] had, or none for SIZE_MAX. Attributes of all other columns are removed, all
// other keys stay. On failure the metadata is unchanged.
bool                bcsv_metadata_select_columns(bcsv_metadata_t metadata, const size_t* sources, size_t count);

// ============================================================================
// Reader API (BCSV binary files)
// ============================================================================
bcsv_reader_t       bcsv_reader_create  (void);
void                bcsv_reader_destroy (bcsv_reader_t reader);

void                bcsv_reader_close   (bcsv_reader_t reader);
// A file without a footer is read once at open to count its complete rows: stream
// mode, or a writer that never reached close(). An interrupted file is no error.
bool                bcsv_reader_open    (bcsv_reader_t reader, const char* filename);
bool                bcsv_reader_open_ex (bcsv_reader_t reader, const char* filename, bool rebuild_footer);  // open with optional footer rebuild
bool                bcsv_reader_is_open (const_bcsv_reader_t reader);
#ifdef _WIN32
const wchar_t*      bcsv_reader_filename(const_bcsv_reader_t reader);
#else
const char*         bcsv_reader_filename(const_bcsv_reader_t reader);
#endif
const_bcsv_layout_t bcsv_reader_layout  (const_bcsv_reader_t reader);    // layout of the open file; NULL if not open (incl. after close)

bool                bcsv_reader_next    (bcsv_reader_t reader);          // read next row sequentially, returns true if row available
                                                                         // false with a bcsv_last_error() text is an error, not the end
bool                bcsv_reader_read    (bcsv_reader_t reader, size_t index); // random-access read by row index, returns true on success
const_bcsv_row_t    bcsv_reader_row     (const_bcsv_reader_t reader);    // returns reference to internal row (no copy); do not change it: the next row reuses its unchanged cells
size_t              bcsv_reader_index   (const_bcsv_reader_t reader);    // sequential: rows consumed (1 after first next()); direct read: 0-based index
size_t              bcsv_reader_count_rows(const_bcsv_reader_t reader);  // total row count: from the footer, or counted in a file without one

const char*         bcsv_reader_error_msg       (const_bcsv_reader_t reader);    // per-handle error message
uint8_t             bcsv_reader_compression_level(const_bcsv_reader_t reader);   // compression level of opened file

// Since 1.6. False for stream-mode files, for interrupted files (the writer never reached
// close(), so rows can be missing at the end) and if the footer is damaged.
bool                bcsv_reader_has_footer      (const_bcsv_reader_t reader);
uint64_t            bcsv_reader_creation_time   (const_bcsv_reader_t reader);    // seconds since 1970; 0 = unknown
// Metadata of the open file as a new object, which the caller frees with bcsv_metadata_destroy.
// Empty if there is none or no file is open; NULL on error.
bcsv_metadata_t     bcsv_reader_copy_metadata       (const_bcsv_reader_t reader); // the user's pairs of header and footer, without the reserved keys
bcsv_metadata_t     bcsv_reader_copy_header_metadata(const_bcsv_reader_t reader); // all pairs of the header
bcsv_metadata_t     bcsv_reader_copy_footer_metadata(const_bcsv_reader_t reader); // all pairs of the footer; empty without a valid one

// ============================================================================
// Writer API (BCSV binary files)
// ============================================================================
// A NULL layout creates a writer with an empty schema (same as an empty Layout).
bcsv_writer_t       bcsv_writer_create      (bcsv_layout_t layout);           // flat (no row codec) writer
bcsv_writer_t       bcsv_writer_create_zoh  (bcsv_layout_t layout);           // zero-order hold writer
bcsv_writer_t       bcsv_writer_create_delta(bcsv_layout_t layout);           // delta + VLE writer
// The row codec by name: "flat", "zoh", "delta" as above, or "delta_sparse" (delta, but
// columns that rarely change cost nothing). NULL for any other name. Since 1.6.
bcsv_writer_t       bcsv_writer_create_ex   (bcsv_layout_t layout, const char* row_codec);
void                bcsv_writer_destroy (bcsv_writer_t writer);

void                bcsv_writer_close   (bcsv_writer_t writer);
void                bcsv_writer_flush   (bcsv_writer_t writer);
// Non-blocking flush (1.5.23): the same packet boundary as bcsv_writer_flush,
// but with the batch codec (the default) the packet is compressed and written
// on the codec's background thread and the call returns without waiting for it.
// A write failure is reported (bcsv_last_error) by the next call that waits for
// that packet: bcsv_writer_flush, bcsv_writer_flush_async with new rows, a write
// at a packet boundary, or close. Other file codecs flush synchronously here.
void                bcsv_writer_flush_async(bcsv_writer_t writer);
// Out-of-range values are clamped, not rejected: compress to 0..9 (0 = no
// compression, a negative value means 9) and block_size_kb to 64..1048576
// (so 0 or a negative value gives the smallest packets, 64 KB).
bool                bcsv_writer_open    (bcsv_writer_t writer, const char* filename, bool overwrite, int compress, int block_size_kb, bcsv_file_flags_t flags);
bool                bcsv_writer_is_open (const_bcsv_writer_t writer);
// True after bcsv_writer_next/bcsv_writer_write failed on a row, e.g. because it
// exceeds MAX_ROW_LENGTH: the row codec's state is desynced and further writes throw
// (reported as errors) until the file is closed. For packet-based file codecs
// (the batch-LZ4 default) bcsv_writer_flush() resynchronises at a packet
// boundary and clears it; stream codecs stay poisoned until close.
bool                bcsv_writer_is_poisoned(const_bcsv_writer_t writer);
#ifdef _WIN32
const wchar_t*      bcsv_writer_filename(const_bcsv_writer_t writer);
#else
const char*         bcsv_writer_filename(const_bcsv_writer_t writer);
#endif
const_bcsv_layout_t bcsv_writer_layout  (const_bcsv_writer_t writer);             // returns layout

bool                bcsv_writer_next    (bcsv_writer_t writer);                   // writes internal row, returns false on error
bool                bcsv_writer_write   (bcsv_writer_t writer, const_bcsv_row_t row); // writes external row, returns false on error
bcsv_row_t          bcsv_writer_row     (bcsv_writer_t writer);                   // returns reference to internal row (no copy)
size_t              bcsv_writer_index   (const_bcsv_writer_t writer);             // returns rows written so far

const char*         bcsv_writer_error_msg       (const_bcsv_writer_t writer);    // per-handle error message
uint8_t             bcsv_writer_compression_level(const_bcsv_writer_t writer);   // compression level
/* Flags actually written to the header, which are not necessarily the ones
 * passed to bcsv_writer_open: the row-codec bits (ZOH, DELTA_ENCODING,
 * DELTA_SPARSE), SCHEMA_SECTION and HEADER_METADATA are set by the writer
 * so the header can never disagree with what it wrote. Check here rather than assuming. Since 1.5.17. */
int                 bcsv_writer_file_flags      (const_bcsv_writer_t writer);

// Settings for the next file, since 1.6. Each call replaces what was set before; close
// forgets them, a failed open keeps them. The writer copies the metadata, which stays the
// caller's. False + bcsv_last_error() for an attribute of a column that the layout does not
// have, and for a key that is in both header and footer.
// Header metadata: before open. It survives a crash and works in every file.
bool                bcsv_writer_set_metadata        (bcsv_writer_t writer, const_bcsv_metadata_t metadata);
// Footer metadata: any time before close, which writes it. A stream-mode file has no
// footer: open fails if there is any, and while such a file is open this call fails.
bool                bcsv_writer_set_footer_metadata (bcsv_writer_t writer, const_bcsv_metadata_t metadata);
// Before open: seconds since 1970, 0 = unknown. Without it open takes the current time.
bool                bcsv_writer_set_creation_time   (bcsv_writer_t writer, uint64_t epoch_seconds);

// ============================================================================
// CSV Reader API
// ============================================================================
// A NULL layout creates a reader/writer with an empty schema.
bcsv_csv_reader_t       bcsv_csv_reader_create  (bcsv_layout_t layout, char delimiter, char decimal_sep);
void                    bcsv_csv_reader_destroy  (bcsv_csv_reader_t reader);

bool                    bcsv_csv_reader_open     (bcsv_csv_reader_t reader, const char* filename, bool has_header);
void                    bcsv_csv_reader_close    (bcsv_csv_reader_t reader);
bool                    bcsv_csv_reader_is_open  (const_bcsv_csv_reader_t reader);
#ifdef _WIN32
const wchar_t*          bcsv_csv_reader_filename (const_bcsv_csv_reader_t reader);
#else
const char*             bcsv_csv_reader_filename (const_bcsv_csv_reader_t reader);
#endif
const_bcsv_layout_t     bcsv_csv_reader_layout   (const_bcsv_csv_reader_t reader);
bool                    bcsv_csv_reader_next     (bcsv_csv_reader_t reader);       // read next CSV row
                                  // At the end, bcsv_last_error() can still hold the "Warning: ..." about a skipped
                                  // line or a defaulted cell: no read failed.
const_bcsv_row_t        bcsv_csv_reader_row      (const_bcsv_csv_reader_t reader); // current row
size_t                  bcsv_csv_reader_index    (const_bcsv_csv_reader_t reader);  // rows read so far
size_t                  bcsv_csv_reader_file_line(const_bcsv_csv_reader_t reader);  // current file line number (1-based)
size_t                  bcsv_csv_reader_parse_error_count(const_bcsv_csv_reader_t reader); // since open: cells that do not fit their column (read as 0 or false), and lines skipped for their number of cells; since 1.6
const char*             bcsv_csv_reader_error_msg(const_bcsv_csv_reader_t reader);  // per-handle error message

// ============================================================================
// CSV Writer API
// ============================================================================
// A NULL layout creates a writer with an empty schema.
bcsv_csv_writer_t       bcsv_csv_writer_create   (bcsv_layout_t layout, char delimiter, char decimal_sep);
void                    bcsv_csv_writer_destroy   (bcsv_csv_writer_t writer);

bool                    bcsv_csv_writer_open      (bcsv_csv_writer_t writer, const char* filename, bool overwrite, bool include_header);
void                    bcsv_csv_writer_close     (bcsv_csv_writer_t writer);
bool                    bcsv_csv_writer_is_open   (const_bcsv_csv_writer_t writer);
#ifdef _WIN32
const wchar_t*          bcsv_csv_writer_filename  (const_bcsv_csv_writer_t writer);
#else
const char*             bcsv_csv_writer_filename  (const_bcsv_csv_writer_t writer);
#endif
const_bcsv_layout_t     bcsv_csv_writer_layout    (const_bcsv_csv_writer_t writer);
bool                    bcsv_csv_writer_next      (bcsv_csv_writer_t writer);                    // writes internal row
bool                    bcsv_csv_writer_write     (bcsv_csv_writer_t writer, const_bcsv_row_t row); // writes external row
bcsv_row_t              bcsv_csv_writer_row       (bcsv_csv_writer_t writer);                    // mutable row handle
size_t                  bcsv_csv_writer_index     (const_bcsv_csv_writer_t writer);               // rows written so far
const char*             bcsv_csv_writer_error_msg (const_bcsv_csv_writer_t writer);               // per-handle error message

// ============================================================================
// Row API
// ============================================================================

// Row lifecycle
bcsv_row_t          bcsv_row_create      (const_bcsv_layout_t layout);            // creates a new row with given layout
bcsv_row_t          bcsv_row_clone       (const_bcsv_row_t row);                  // creates a copy of an existing row
void                bcsv_row_destroy     (bcsv_row_t row);                        // destroys a row created with bcsv_row_create
void                bcsv_row_clear       (bcsv_row_t row);                        // clears all values in the row
void                bcsv_row_assign      (bcsv_row_t dest, const_bcsv_row_t src); // assigns src row data to dest row

// Single value access
const_bcsv_layout_t bcsv_row_layout     (const_bcsv_row_t row);                   // returns layout of the row
bool                bcsv_row_get_bool   (const_bcsv_row_t row, int col);
uint8_t             bcsv_row_get_uint8  (const_bcsv_row_t row, int col);
uint16_t            bcsv_row_get_uint16 (const_bcsv_row_t row, int col);
uint32_t            bcsv_row_get_uint32 (const_bcsv_row_t row, int col);
uint64_t            bcsv_row_get_uint64 (const_bcsv_row_t row, int col);
int8_t              bcsv_row_get_int8   (const_bcsv_row_t row, int col);
int16_t             bcsv_row_get_int16  (const_bcsv_row_t row, int col);
int32_t             bcsv_row_get_int32  (const_bcsv_row_t row, int col);
int64_t             bcsv_row_get_int64  (const_bcsv_row_t row, int col);
float               bcsv_row_get_float  (const_bcsv_row_t row, int col);         // strict: DOUBLE columns are an error, not narrowed
double              bcsv_row_get_double (const_bcsv_row_t row, int col);         // widens losslessly: bool/int8..int32/uint8..uint32/float16/float8/float/double; int64/uint64/string = error
const char*         bcsv_row_get_string (const_bcsv_row_t row, int col);         // valid until the cell changes
float               bcsv_row_get_float16(const_bcsv_row_t row, int col);         // exact
float               bcsv_row_get_float8 (const_bcsv_row_t row, int col);         // exact; for FLOAT8_E4M3 and FLOAT8_E5M2 columns

// Checked twins of the getters above: true + *out on success; false +
// bcsv_last_error() on bad index or type mismatch (*out untouched). Each twin
// applies exactly the type rule of its plain getter. See docs/adr/0006.
bool                bcsv_row_try_get_bool   (const_bcsv_row_t row, int col, bool*        out);
bool                bcsv_row_try_get_uint8  (const_bcsv_row_t row, int col, uint8_t*     out);
bool                bcsv_row_try_get_uint16 (const_bcsv_row_t row, int col, uint16_t*    out);
bool                bcsv_row_try_get_uint32 (const_bcsv_row_t row, int col, uint32_t*    out);
bool                bcsv_row_try_get_uint64 (const_bcsv_row_t row, int col, uint64_t*    out);
bool                bcsv_row_try_get_int8   (const_bcsv_row_t row, int col, int8_t*      out);
bool                bcsv_row_try_get_int16  (const_bcsv_row_t row, int col, int16_t*     out);
bool                bcsv_row_try_get_int32  (const_bcsv_row_t row, int col, int32_t*     out);
bool                bcsv_row_try_get_int64  (const_bcsv_row_t row, int col, int64_t*     out);
bool                bcsv_row_try_get_float  (const_bcsv_row_t row, int col, float*       out);
bool                bcsv_row_try_get_double (const_bcsv_row_t row, int col, double*      out);
bool                bcsv_row_try_get_string (const_bcsv_row_t row, int col, const char** out);  // *out valid until the cell changes
bool                bcsv_row_try_get_float16(const_bcsv_row_t row, int col, float*       out);
bool                bcsv_row_try_get_float8 (const_bcsv_row_t row, int col, float*       out);
void                bcsv_row_set_bool   (bcsv_row_t row, int col, bool        value);
void                bcsv_row_set_uint8  (bcsv_row_t row, int col, uint8_t     value);
void                bcsv_row_set_uint16 (bcsv_row_t row, int col, uint16_t    value);
void                bcsv_row_set_uint32 (bcsv_row_t row, int col, uint32_t    value);
void                bcsv_row_set_uint64 (bcsv_row_t row, int col, uint64_t    value);
void                bcsv_row_set_int8   (bcsv_row_t row, int col, int8_t      value);
void                bcsv_row_set_int16  (bcsv_row_t row, int col, int16_t     value);
void                bcsv_row_set_int32  (bcsv_row_t row, int col, int32_t     value);
void                bcsv_row_set_int64  (bcsv_row_t row, int col, int64_t     value);
void                bcsv_row_set_float  (bcsv_row_t row, int col, float       value);
void                bcsv_row_set_double (bcsv_row_t row, int col, double      value);
void                bcsv_row_set_string (bcsv_row_t row, int col, const char* value);
// Stores the nearest value, ties to even. A value that is too large becomes infinity, or NaN
// in a FLOAT8_E4M3 column, which has no infinity. set_float8 takes both FLOAT8 types.
// Both take float, so a double argument is rounded twice: to float, then to the column type.
void                bcsv_row_set_float16(bcsv_row_t row, int col, float       value);
void                bcsv_row_set_float8 (bcsv_row_t row, int col, float       value);

// Vectorized access - bulk get/set multiple consecutive columns of the same type
// dst/src: pointer to array buffer (may be NULL only when count == 0)
// start_col: starting column index (0-based; negative or out-of-range is an error)
// count: number of consecutive columns to read/write (bounds checked overflow-safely)
// Every column in range must have the exact type of the call; checked in every build.
void                bcsv_row_get_bool_array   (const_bcsv_row_t row, int start_col, bool*     dst, size_t count);
void                bcsv_row_get_uint8_array  (const_bcsv_row_t row, int start_col, uint8_t*  dst, size_t count);
void                bcsv_row_get_uint16_array (const_bcsv_row_t row, int start_col, uint16_t* dst, size_t count);
void                bcsv_row_get_uint32_array (const_bcsv_row_t row, int start_col, uint32_t* dst, size_t count);
void                bcsv_row_get_uint64_array (const_bcsv_row_t row, int start_col, uint64_t* dst, size_t count);
void                bcsv_row_get_int8_array   (const_bcsv_row_t row, int start_col, int8_t*   dst, size_t count);
void                bcsv_row_get_int16_array  (const_bcsv_row_t row, int start_col, int16_t*  dst, size_t count);
void                bcsv_row_get_int32_array  (const_bcsv_row_t row, int start_col, int32_t*  dst, size_t count);
void                bcsv_row_get_int64_array  (const_bcsv_row_t row, int start_col, int64_t*  dst, size_t count);
void                bcsv_row_get_float_array  (const_bcsv_row_t row, int start_col, float*    dst, size_t count);
void                bcsv_row_get_double_array (const_bcsv_row_t row, int start_col, double*   dst, size_t count);
void                bcsv_row_set_bool_array   (bcsv_row_t row, int start_col, const bool*     src, size_t count);
void                bcsv_row_set_uint8_array  (bcsv_row_t row, int start_col, const uint8_t*  src, size_t count);
void                bcsv_row_set_uint16_array (bcsv_row_t row, int start_col, const uint16_t* src, size_t count);
void                bcsv_row_set_uint32_array (bcsv_row_t row, int start_col, const uint32_t* src, size_t count);
void                bcsv_row_set_uint64_array (bcsv_row_t row, int start_col, const uint64_t* src, size_t count);
void                bcsv_row_set_int8_array   (bcsv_row_t row, int start_col, const int8_t*   src, size_t count);
void                bcsv_row_set_int16_array  (bcsv_row_t row, int start_col, const int16_t*  src, size_t count);
void                bcsv_row_set_int32_array  (bcsv_row_t row, int start_col, const int32_t*  src, size_t count);
void                bcsv_row_set_int64_array  (bcsv_row_t row, int start_col, const int64_t*  src, size_t count);
void                bcsv_row_set_float_array  (bcsv_row_t row, int start_col, const float*    src, size_t count);
void                bcsv_row_set_double_array (bcsv_row_t row, int start_col, const double*   src, size_t count);

// Debug
const char*         bcsv_row_to_string  (const_bcsv_row_t row);                   // debug string (thread-local buffer, valid until next call)

// Column count
size_t              bcsv_row_column_count(const_bcsv_row_t row);                   // number of columns in this row's layout

// ============================================================================
// Row Visit API (read-only visitor pattern via callback)
// ============================================================================
// Visits each column in [start_col, start_col+count) calling cb once per column.
// For each column the callback receives: column index, column type, pointer to
// value (bool*, uint8_t*, ..., const char* for STRING), and user_data.
// Numeric pointers remain valid only for the duration of the callback invocation.
void                bcsv_row_visit_const(const_bcsv_row_t row, size_t start_col, size_t count,
                                          bcsv_visit_callback_t cb, void* user_data);

// ============================================================================
// Sampler API (expression-based filter + project over a Reader)
// ============================================================================
// Creates a sampler attached to an opened reader. The sampler does NOT take
// ownership of the reader — the caller must keep the reader open and destroy
// it after the sampler is destroyed.
bcsv_sampler_t      bcsv_sampler_create         (bcsv_reader_t reader);
void                bcsv_sampler_destroy        (bcsv_sampler_t sampler);

// Compile a conditional (filter) expression. Returns true on success.
// On failure, bcsv_sampler_error_msg() reports the compilation error.
bool                bcsv_sampler_set_conditional(bcsv_sampler_t sampler, const char* expr);

// Compile a selection (projection) expression. Returns true on success.
bool                bcsv_sampler_set_selection  (bcsv_sampler_t sampler, const char* expr);

// Get the compiled expressions (empty if not set)
const char*         bcsv_sampler_get_conditional(const_bcsv_sampler_t sampler);
const char*         bcsv_sampler_get_selection  (const_bcsv_sampler_t sampler);

// Set/get boundary mode (TRUNCATE or EXPAND)
void                bcsv_sampler_set_mode       (bcsv_sampler_t sampler, bcsv_sampler_mode_t mode);
bcsv_sampler_mode_t bcsv_sampler_get_mode       (const_bcsv_sampler_t sampler);

// Advance to next matching row. Returns true if a row is available;
// false with a bcsv_last_error() text is an error, not the end.
bool                bcsv_sampler_next           (bcsv_sampler_t sampler);

// Current output row (valid after a successful bcsv_sampler_next)
const_bcsv_row_t    bcsv_sampler_row            (const_bcsv_sampler_t sampler);

// Output layout (reflects selection projection; equals source layout if no selection set)
const_bcsv_layout_t bcsv_sampler_output_layout  (const_bcsv_sampler_t sampler);

// Source-file row index of the current output row
size_t              bcsv_sampler_source_row_pos (const_bcsv_sampler_t sampler);

// Last error/compile-error message (empty if no error)
const char*         bcsv_sampler_error_msg      (const_bcsv_sampler_t sampler);

// ============================================================================
// Columnar Bulk I/O API
// ============================================================================
// Read up to max_rows rows from an opened reader into column-oriented buffers.
// bufs is an array of num_cols pointers. For numeric columns, each pointer must
// point to a pre-allocated buffer of element type matching the column type;
// FLOAT16 and FLOAT8 are raw bits (uint16_t, uint8_t), here and when writing.
// For string columns, the pointer is ignored (strings are stored internally
// and retrieved via bcsv_reader_column_string).
// Returns the number of rows actually read (may be less than max_rows at EOF).
// If it stopped before max_rows for another reason than the end of the data,
// bcsv_last_error() says why.
size_t              bcsv_reader_read_columns    (bcsv_reader_t reader, void** bufs,
                                                 size_t num_cols, size_t max_rows);

// Retrieve a string from the internal buffer after bcsv_reader_read_columns.
// col is the column index, row is the row index (0-based within the batch).
// Returns empty string if indices are out of range.
const char*         bcsv_reader_column_string   (bcsv_reader_t reader, size_t col, size_t row);

// Number of strings stored for a given column after bcsv_reader_read_columns.
size_t              bcsv_reader_column_string_count(bcsv_reader_t reader, size_t col);

// Pack all strings for a column into a contiguous null-terminated buffer.
// Returns total bytes needed (including null terminators).
// If out_buf is NULL or buf_size is 0, returns required size without writing.
size_t              bcsv_reader_column_strings_packed(bcsv_reader_t reader, size_t col,
                                                      char* out_buf, size_t buf_size);

// Write num_rows rows from column-oriented buffers through an opened writer.
// bufs is an array of num_cols pointers. For numeric columns, each pointer
// must point to a buffer of element type matching the column type.
// For string columns, bufs[c] must be a const char** (array of C string
// pointers, one per row). Returns true on success.
bool                bcsv_writer_write_columns   (bcsv_writer_t writer, const void** bufs,
                                                 size_t num_cols, size_t num_rows);

// Return the compact wire payload size in bytes for one row: the sum of the
// fixed-size column widths (excludes STRING cells and alignment padding).
// Useful for buffer pre-allocation, not as sizeof(Row's aligned scalar buffer).
size_t              bcsv_layout_row_data_size   (const_bcsv_layout_t layout);

// Retrieve file flags as reported by the reader (only valid after open).
int                 bcsv_reader_file_flags      (const_bcsv_reader_t reader);

// ============================================================================
// Conversion API (since 1.6)
// ============================================================================
// Zero-initialise the structs and set struct_size to sizeof: zero means the default for
// every field. Later releases add fields at the end. The library accepts smaller structs of
// older programs, and larger ones of newer programs if the options it does not know are zero.
typedef struct {
    size_t                struct_size;         // sizeof(bcsv_convert_options_t)
    const char*           row_codec;           // "flat", "zoh", "delta", "delta_sparse"; NULL: as in the input
    const char*           file_codec;          // "stream", "stream_lz4", "packet", "packet_lz4", "packet_lz4_batch",
                                               // "packet_zstd_batch"; NULL: as in the input
    const_bcsv_metadata_t header_metadata;     // replaces that of the input; NULL: keep it. Copied, stays the caller's
    const_bcsv_metadata_t footer_metadata;     // likewise
    bcsv_format_t         target;              // for 1.5, NULL codecs that 1.5 lacks become "delta" and "packet_lz4_batch"
    int                   compression_level;   // 1 to 9; 0: as in the input, or the default if the compression changes
    int                   block_size_kb;       // packet size, 64 to 1048576; 0: as in the input
    bool                  drop_metadata;       // only for 1.5, which has none: leave it out instead of failing
    bool                  widen_small_floats;  // only for 1.5: store FLOAT16 and FLOAT8 columns as FLOAT instead of failing
    bool                  salvage;             // convert the rows before the first damage instead of failing
    bool                  overwrite;           // replace an existing output file
    const uint64_t*       creation_time;       // seconds since 1970, 0 = unknown; NULL: as in the input
} bcsv_convert_options_t;

typedef struct {
    size_t                struct_size;         // sizeof(bcsv_convert_report_t)
    uint64_t              rows;                // rows in the output
    const char* const*    changes;             // what differs from the input, in words, e.g. "row codec: delta_sparse -> delta".
                                               // Owned by the library, do not free: valid until the next bcsv_convert_file on this thread
    size_t                change_count;        // number of texts in changes
    bool                  packets_copied;      // the data was copied, not decoded and written again
} bcsv_convert_report_t;

// Write a file of any readable version to another path, with other codecs or metadata, or so
// that programs of bcsv 1.5 can read it. in_filename stays unchanged. The output is read back
// and compared before it gets its name. options may be NULL (defaults), report too.
// An interrupted recording (no footer, the last packet or row may be cut) is no error: all
// complete rows are converted, and changes says that data may be missing. Damage is an error,
// unless salvage is set; a damaged file header always is.
// False + bcsv_last_error() on failure: there is no output then, an existing one and
// *report are unchanged.
bool                bcsv_convert_file           (const char* in_filename, const char* out_filename,
                                                 const bcsv_convert_options_t* options, bcsv_convert_report_t* report);

#ifdef __cplusplus
}
#endif

#endif // BCSV_C_API_H
