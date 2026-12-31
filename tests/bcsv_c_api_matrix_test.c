/*
 * Copyright (c) 2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/*
 * The C side of the cross-language matrix (tests/matrix/README.md): every writer of the
 * C API makes the committed fixtures, and every reader of it reads them and the golden
 * files of released versions.
 */

#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#pragma warning(disable: 4127)  /* conditional expression is constant */
#endif

#include "../include/bcsv/bcsv_c_api.h"
#include "test_temp_utils.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, failures = 0;
static char context[256];

#define CHECK(cond) do { \
    ++checks; \
    if (!(cond)) { ++failures; printf("FAIL line %d [%s]: %s (%s)\n", __LINE__, context, #cond, bcsv_last_error()); } \
} while (0)

#define MAX_COLS 32
#define MAX_ROWS 32
#define CREATION_TIME 1700000000u
#define FLUSH_AFTER 8

/* ── data.tsv ──────────────────────────────────────────────────────── */

static char*       g_text;
static const char* g_names[MAX_COLS];
static bcsv_type_t g_types[MAX_COLS];
static const char* g_cells[MAX_ROWS][MAX_COLS];
static size_t      g_cols, g_rows;

static char* read_file(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    const long length = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* data = (char*)malloc((size_t)length + 1);
    if (!data || fread(data, 1, (size_t)length, f) != (size_t)length) { printf("cannot read %s\n", path); exit(1); }
    fclose(f);
    data[length] = '\0';
    if (size) *size = (size_t)length;
    return data;
}

/* Cuts `*cursor` at the next `separator` and returns the piece in front of it. */
static char* cut(char** cursor, char separator) {
    char* piece = *cursor;
    char* end = strchr(piece, separator);
    if (end) { *end = '\0'; *cursor = end + 1; }
    else     { *cursor = piece + strlen(piece); }
    return piece;
}

static bcsv_type_t type_by_name(const char* name) {
    static const char* const names[] = {"bool", "uint8", "uint16", "uint32", "uint64", "int8", "int16", "int32", "int64",
                                        "float", "double", "string", "float16", "float8_e4m3", "float8_e5m2"};
    for (int t = 0; t < 15; ++t) {
        if (strcmp(name, names[t]) == 0) return (bcsv_type_t)t;
    }
    printf("unknown type %s\n", name);
    exit(1);
}

static void load_table(void) {
    g_text = read_file(BCSV_MATRIX_DIR "/data.tsv", NULL);
    for (char* r = strchr(g_text, '\r'); r; r = strchr(r, '\r')) memmove(r, r + 1, strlen(r));
    char* cursor = g_text;
    for (char* line = cut(&cursor, '\n'); *line; ) { g_names[g_cols++] = cut(&line, '\t'); }
    char* types = cut(&cursor, '\n');
    for (size_t c = 0; c < g_cols; ++c) g_types[c] = type_by_name(cut(&types, '\t'));
    while (*cursor && g_rows < MAX_ROWS) {
        char* line = cut(&cursor, '\n');
        for (size_t c = 0; c < g_cols; ++c) g_cells[g_rows][c] = cut(&line, '\t');  /* the last one can be empty */
        ++g_rows;
    }
}

/* "nan" is the positive quiet NaN in every language. */
static float parse_float(const char* s) {
    if (strcmp(s, "nan") == 0) {
        const uint32_t bits = 0x7FC00000u;
        float v;
        memcpy(&v, &bits, sizeof(v));
        return v;
    }
    return strtof(s, NULL);
}

static double parse_double(const char* s) {
    if (strcmp(s, "nan") == 0) {
        const uint64_t bits = 0x7FF8000000000000ull;
        double v;
        memcpy(&v, &bits, sizeof(v));
        return v;
    }
    return strtod(s, NULL);
}

static bcsv_layout_t make_layout(void) {
    bcsv_layout_t layout = bcsv_layout_create();
    for (size_t c = 0; c < g_cols; ++c) CHECK(bcsv_layout_add_column(layout, c, g_names[c], g_types[c]));
    return layout;
}

/* By the types of the row's layout: a downgraded file has FLOAT where data.tsv has a small float. */
static void set_row(bcsv_row_t row, size_t r) {
    for (int c = 0; c < (int)g_cols; ++c) {
        const char* s = g_cells[r][c];
        switch (bcsv_layout_column_type(bcsv_row_layout(row), (size_t)c)) {
            case BCSV_TYPE_BOOL:   bcsv_row_set_bool(row, c, s[0] == '1'); break;
            case BCSV_TYPE_UINT8:  bcsv_row_set_uint8(row, c, (uint8_t)strtoull(s, NULL, 10)); break;
            case BCSV_TYPE_UINT16: bcsv_row_set_uint16(row, c, (uint16_t)strtoull(s, NULL, 10)); break;
            case BCSV_TYPE_UINT32: bcsv_row_set_uint32(row, c, (uint32_t)strtoull(s, NULL, 10)); break;
            case BCSV_TYPE_UINT64: bcsv_row_set_uint64(row, c, (uint64_t)strtoull(s, NULL, 10)); break;
            case BCSV_TYPE_INT8:   bcsv_row_set_int8(row, c, (int8_t)strtoll(s, NULL, 10)); break;
            case BCSV_TYPE_INT16:  bcsv_row_set_int16(row, c, (int16_t)strtoll(s, NULL, 10)); break;
            case BCSV_TYPE_INT32:  bcsv_row_set_int32(row, c, (int32_t)strtoll(s, NULL, 10)); break;
            case BCSV_TYPE_INT64:  bcsv_row_set_int64(row, c, (int64_t)strtoll(s, NULL, 10)); break;
            case BCSV_TYPE_FLOAT:  bcsv_row_set_float(row, c, parse_float(s)); break;
            case BCSV_TYPE_DOUBLE: bcsv_row_set_double(row, c, parse_double(s)); break;
            case BCSV_TYPE_STRING: bcsv_row_set_string(row, c, s); break;
            case BCSV_TYPE_FLOAT16: bcsv_row_set_float16(row, c, parse_float(s)); break;
            default:               bcsv_row_set_float8(row, c, parse_float(s)); break;
        }
    }
}

/* ── Canonical form of a row, the same in every language ───────────── */

typedef struct { char* data; size_t size, capacity; } Bytes;

static void append(Bytes* out, const void* data, size_t size) {
    if (out->size + size > out->capacity) {
        out->capacity = (out->size + size) * 2 + 64;
        out->data = (char*)realloc(out->data, out->capacity);
        if (!out->data) exit(1);
    }
    if (size) memcpy(out->data + out->size, data, size);
    out->size += size;
}

static void append_float(Bytes* out, float v)   { if (v != v) v = parse_float("nan");  append(out, &v, sizeof(v)); }
static void append_double(Bytes* out, double v) { if (v != v) v = parse_double("nan"); append(out, &v, sizeof(v)); }

static void append_string(Bytes* out, const char* s) {
    const uint32_t length = (uint32_t)strlen(s);
    append(out, &length, sizeof(length));
    append(out, s, length);
}

/* The strict getter and its try_get twin have to agree. */
#define GET_CHECKED(ctype, name) do { \
    ctype a = bcsv_row_get_##name(row, c), b; \
    CHECK(bcsv_row_try_get_##name(row, c, &b) && memcmp(&a, &b, sizeof(a)) == 0); \
    append(out, &a, sizeof(a)); \
} while (0)

static void append_cell(Bytes* out, const_bcsv_row_t row, int c, bcsv_type_t type) {
    switch (type) {
        case BCSV_TYPE_BOOL:   GET_CHECKED(bool, bool); break;
        case BCSV_TYPE_UINT8:  GET_CHECKED(uint8_t, uint8); break;
        case BCSV_TYPE_UINT16: GET_CHECKED(uint16_t, uint16); break;
        case BCSV_TYPE_UINT32: GET_CHECKED(uint32_t, uint32); break;
        case BCSV_TYPE_UINT64: GET_CHECKED(uint64_t, uint64); break;
        case BCSV_TYPE_INT8:   GET_CHECKED(int8_t, int8); break;
        case BCSV_TYPE_INT16:  GET_CHECKED(int16_t, int16); break;
        case BCSV_TYPE_INT32:  GET_CHECKED(int32_t, int32); break;
        case BCSV_TYPE_INT64:  GET_CHECKED(int64_t, int64); break;
        case BCSV_TYPE_STRING: {
            const char* s = bcsv_row_get_string(row, c);
            const char* t = NULL;
            CHECK(bcsv_row_try_get_string(row, c, &t) && strcmp(s, t) == 0);
            append_string(out, s);
            break;
        }
        case BCSV_TYPE_DOUBLE: {
            double v;
            CHECK(bcsv_row_try_get_double(row, c, &v));
            append_double(out, bcsv_row_get_double(row, c));
            break;
        }
        default: {
            float v = 0, w = 0;
            if (type == BCSV_TYPE_FLOAT) {
                v = bcsv_row_get_float(row, c);
                CHECK(bcsv_row_try_get_float(row, c, &w));
            } else if (type == BCSV_TYPE_FLOAT16) {
                v = bcsv_row_get_float16(row, c);
                CHECK(bcsv_row_try_get_float16(row, c, &w));
            } else {
                v = bcsv_row_get_float8(row, c);
                CHECK(bcsv_row_try_get_float8(row, c, &w));
            }
            CHECK(memcmp(&v, &w, sizeof(v)) == 0);
            const double wide = bcsv_row_get_double(row, c);
            CHECK(v != v ? wide != wide : wide == (double)v);
            append_float(out, v);
            break;
        }
    }
}

/* What a row of data.tsv is in the canonical form, without the library. */
static void append_expected(Bytes* out, size_t r) {
    for (size_t c = 0; c < g_cols; ++c) {
        const char* s = g_cells[r][c];
        const uint64_t u = strtoull(s, NULL, 10);
        const int64_t i = (int64_t)strtoll(s, NULL, 10);
        switch (g_types[c]) {
            case BCSV_TYPE_BOOL:   { const char v = s[0] == '1'; append(out, &v, 1); break; }
            case BCSV_TYPE_UINT8:  { const uint8_t v = (uint8_t)u;   append(out, &v, sizeof(v)); break; }
            case BCSV_TYPE_UINT16: { const uint16_t v = (uint16_t)u; append(out, &v, sizeof(v)); break; }
            case BCSV_TYPE_UINT32: { const uint32_t v = (uint32_t)u; append(out, &v, sizeof(v)); break; }
            case BCSV_TYPE_UINT64: append(out, &u, sizeof(u)); break;
            case BCSV_TYPE_INT8:   { const int8_t v = (int8_t)i;   append(out, &v, sizeof(v)); break; }
            case BCSV_TYPE_INT16:  { const int16_t v = (int16_t)i; append(out, &v, sizeof(v)); break; }
            case BCSV_TYPE_INT32:  { const int32_t v = (int32_t)i; append(out, &v, sizeof(v)); break; }
            case BCSV_TYPE_INT64:  append(out, &i, sizeof(i)); break;
            case BCSV_TYPE_DOUBLE: append_double(out, parse_double(s)); break;
            case BCSV_TYPE_STRING: append_string(out, s); break;
            default:               append_float(out, parse_float(s)); break;
        }
    }
}

static void check_row(const_bcsv_row_t row, size_t r, int widened) {
    Bytes actual = {0}, expected = {0};
    CHECK(row != NULL && bcsv_row_column_count(row) == g_cols);
    if (!row) return;
    for (size_t c = 0; c < g_cols; ++c) {
        const int small = g_types[c] >= BCSV_TYPE_FLOAT16;
        append_cell(&actual, row, (int)c, widened && small ? BCSV_TYPE_FLOAT : g_types[c]);
    }
    append_expected(&expected, r);
    CHECK(actual.size == expected.size && memcmp(actual.data, expected.data, actual.size) == 0);
    free(actual.data);
    free(expected.data);
}

/* ── Metadata ──────────────────────────────────────────────────────── */

#define KEY(k) k, sizeof(k) - 1

static const char JSON_VALUE[] = "{\"a\":[1,2.5,true,null],\"\xC3\xBC\":\"x\"}";
static const char STRING_VALUE[] = "Gr\xC3\xBC\xC3\x9F" "e\0\xE2\x82\xAC";
static const unsigned char BYTES_VALUE[] = {0, 1, 255, 0};

static bcsv_metadata_t header_pairs(void) {
    bcsv_metadata_t m = bcsv_metadata_create();
    CHECK(bcsv_metadata_set_null(m, KEY("test.null")));
    CHECK(bcsv_metadata_set_bool(m, KEY("test.bool"), true));
    CHECK(bcsv_metadata_set_int64(m, KEY("test.int"), INT64_MIN));
    CHECK(bcsv_metadata_set_uint64(m, KEY("test.uint"), UINT64_MAX));
    CHECK(bcsv_metadata_set_double(m, KEY("test.double"), 0.1));
    CHECK(bcsv_metadata_set_data(m, KEY("test.string"), BCSV_META_STRING, STRING_VALUE, sizeof(STRING_VALUE) - 1));
    CHECK(bcsv_metadata_set_data(m, KEY("test.json"), BCSV_META_JSON, JSON_VALUE, sizeof(JSON_VALUE) - 1));
    CHECK(bcsv_metadata_set_data(m, KEY("test.bytes"), BCSV_META_BYTES, BYTES_VALUE, sizeof(BYTES_VALUE)));
    CHECK(bcsv_metadata_set_bool(m, KEY("bcsv.col.0.index"), true));
    CHECK(bcsv_metadata_set_data(m, KEY("bcsv.col.9.unit"), BCSV_META_STRING, "m/s", 3));
    CHECK(bcsv_metadata_set_data(m, KEY("bcsv.col.9.description"), BCSV_META_STRING, "speed", 5));
    return m;
}

static bcsv_metadata_t footer_pairs(void) {
    bcsv_metadata_t m = bcsv_metadata_create();
    CHECK(bcsv_metadata_set_int64(m, KEY("test.rows"), 20));
    CHECK(bcsv_metadata_set_data(m, KEY("test.note"), BCSV_META_STRING, "done", 4));
    CHECK(bcsv_metadata_set_uint64(m, KEY("bcsv.col.9.nulls_filled"), 3));
    return m;
}

/* Same keys, types and values; `actual` is destroyed, and `expected` if `owned`. */
static void check_metadata(bcsv_metadata_t actual, bcsv_metadata_t expected) {
    CHECK(actual != NULL);
    CHECK(bcsv_metadata_count(actual) == bcsv_metadata_count(expected));
    for (size_t i = 0; i < bcsv_metadata_count(expected); ++i) {
        size_t key_len = 0, len = 0, actual_len = 0;
        const char* key = bcsv_metadata_key(expected, i, &key_len);
        const size_t k = bcsv_metadata_find(actual, key, key_len);
        CHECK(k != SIZE_MAX);
        if (k == SIZE_MAX) continue;
        const bcsv_meta_type_t type = bcsv_metadata_type(expected, i);
        CHECK(bcsv_metadata_type(actual, k) == type);
        if (bcsv_metadata_type(actual, k) != type) continue;
        switch (type) {
            case BCSV_META_NULL: break;
            case BCSV_META_BOOL: {
                bool a = false, b = true;
                CHECK(bcsv_metadata_get_bool(actual, k, &a) && bcsv_metadata_get_bool(expected, i, &b) && a == b);
                break;
            }
            case BCSV_META_INT64: {
                int64_t a = 0, b = 1;
                CHECK(bcsv_metadata_get_int64(actual, k, &a) && bcsv_metadata_get_int64(expected, i, &b) && a == b);
                break;
            }
            case BCSV_META_UINT64: {
                uint64_t a = 0, b = 1;
                CHECK(bcsv_metadata_get_uint64(actual, k, &a) && bcsv_metadata_get_uint64(expected, i, &b) && a == b);
                break;
            }
            case BCSV_META_DOUBLE: {
                double a = 0, b = 1;
                CHECK(bcsv_metadata_get_double(actual, k, &a) && bcsv_metadata_get_double(expected, i, &b) && a == b);
                break;
            }
            default: {
                const void* a = bcsv_metadata_get_data(actual, k, &actual_len);
                const void* b = bcsv_metadata_get_data(expected, i, &len);
                CHECK(a && b && actual_len == len && memcmp(a, b, len) == 0);
                break;
            }
        }
    }
    bcsv_metadata_destroy(actual);
}

/* ── The fixtures ──────────────────────────────────────────────────── */

static const char* const ROW_CODECS[] = {"flat", "zoh", "delta", "delta_sparse"};

typedef struct {
    const char* name;
    int         flags, level, same_bytes, plain;
} FileCodec;

static const FileCodec FILE_CODECS[] = {
    {"stream", BCSV_FLAG_STREAM_MODE, 0, 1, 1},
    {"stream_lz4", BCSV_FLAG_STREAM_MODE, 1, 0, 0},
    {"packet", BCSV_FLAG_NONE, 0, 1, 1},
    {"packet_lz4", BCSV_FLAG_NONE, 1, 0, 0},
    {"packet_lz4_batch", BCSV_FLAG_BATCH_COMPRESS, 6, 0, 0},
#ifdef BCSV_HAS_ZSTD
    {"packet_zstd_batch", BCSV_FLAG_BATCH_COMPRESS | BCSV_FLAG_ZSTD_COMPRESS, 3, 1, 1},
#endif
};
#define FILE_CODEC_COUNT (sizeof(FILE_CODECS) / sizeof(FILE_CODECS[0]))

/* Equal, but for what a patch release changes: the patch byte at offset 14 and the header checksum. */
static void check_same_file(const char* actual, const char* expected) {
    size_t a_size = 0, b_size = 0, count = 0, first = 0, second = 0, last = 0;
    char* a = read_file(actual, &a_size);
    char* b = read_file(expected, &b_size);
    CHECK(a_size == b_size);
    for (size_t i = 0; a_size == b_size && i < a_size; ++i) {
        if (a[i] == b[i]) continue;
        if (count == 0) first = i;
        if (count == 1) second = i;
        last = i;
        ++count;
    }
    CHECK(count == 0 || (first == 14 && count <= 5 && (count == 1 || last - second < 4)));
    free(a);
    free(b);
}

static void fixture_path(char* out, size_t cap, const char* row_codec, const char* file_codec, const char* suffix) {
    snprintf(out, cap, "%s/files/%s%s%s%s.bcsv", BCSV_MATRIX_DIR, row_codec, *file_codec ? "_" : "", file_codec, suffix);
}

/* ── Readers ───────────────────────────────────────────────────────── */

static const size_t SIZES[] = {sizeof(bool), 1, 2, 4, 8, 1, 2, 4, 8, 4, 8, 0, 2, 1, 1};

/* The stored bytes of every cell: a small float is its bit pattern. A NaN that was widened keeps a payload. */
static void collect_cell(size_t col, bcsv_type_t type, const void* value, void* user) {
    Bytes* out = (Bytes*)user;
    (void)col;
    CHECK(value != NULL);
    if (type == BCSV_TYPE_STRING) append_string(out, (const char*)value);   /* strings come as C strings */
    else if (type == BCSV_TYPE_FLOAT) { float v; memcpy(&v, value, sizeof(v)); append_float(out, v); }
    else if (type == BCSV_TYPE_DOUBLE) { double v; memcpy(&v, value, sizeof(v)); append_double(out, v); }
    else append(out, value, SIZES[type]);
}

/* The same of row `r` of data.tsv, set into a row of `layout`. */
static void collect_expected(Bytes* out, bcsv_layout_t layout, size_t r) {
    bcsv_row_t row = bcsv_row_create(layout);
    set_row(row, r);
    bcsv_row_visit_const(row, 0, g_cols, collect_cell, out);
    bcsv_row_destroy(row);
}

static void check_columns(bcsv_reader_t reader) {
    enum { CHUNK = 7 };   /* several calls, over the packet boundary */
    void* bufs[MAX_COLS];
    size_t total = 0, n;
    bcsv_layout_t layout = bcsv_layout_clone(bcsv_reader_layout(reader));
    for (size_t c = 0; c < g_cols; ++c) bufs[c] = malloc(CHUNK * sizeof(uint64_t));
    while ((n = bcsv_reader_read_columns(reader, bufs, g_cols, CHUNK)) > 0) {
        for (size_t i = 0; i < n && total < g_rows; ++i, ++total) {
            Bytes actual = {0}, expected = {0};
            for (size_t c = 0; c < g_cols; ++c) {
                const bcsv_type_t type = bcsv_layout_column_type(layout, c);
                const void* cell = type == BCSV_TYPE_STRING ? (const void*)bcsv_reader_column_string(reader, c, i)
                                                            : (const void*)((const char*)bufs[c] + i * SIZES[type]);
                collect_cell(c, type, cell, &actual);
            }
            collect_expected(&expected, layout, total);
            CHECK(actual.size == expected.size && memcmp(actual.data, expected.data, actual.size) == 0);
            free(actual.data);
            free(expected.data);
        }
    }
    CHECK(total == g_rows);
    for (size_t c = 0; c < g_cols; ++c) free(bufs[c]);
    bcsv_layout_destroy(layout);
}

static void check_file(const char* path, int stream, int plain, int widened) {
    bcsv_reader_t reader = bcsv_reader_create();
    CHECK(bcsv_reader_open(reader, path));
    if (!bcsv_reader_is_open(reader)) { bcsv_reader_destroy(reader); return; }

    CHECK(bcsv_reader_creation_time(reader) == CREATION_TIME);
    CHECK(bcsv_reader_has_footer(reader) == !stream);
    CHECK(((bcsv_reader_file_flags(reader) & BCSV_FLAG_HEADER_METADATA) != 0) == !plain);
    bcsv_metadata_t empty = bcsv_metadata_create(), header = header_pairs(), footer = footer_pairs();
    check_metadata(bcsv_reader_copy_header_metadata(reader), plain ? empty : header);
    check_metadata(bcsv_reader_copy_footer_metadata(reader), plain || stream ? empty : footer);
    /* the user's pairs of both, without the reserved keys */
    bcsv_metadata_t user = bcsv_reader_copy_metadata(reader);
    CHECK(bcsv_metadata_count(user) == (plain ? 0u : stream ? 8u : 10u));
    bcsv_metadata_destroy(user);
    bcsv_metadata_destroy(empty);
    bcsv_metadata_destroy(header);
    bcsv_metadata_destroy(footer);

    const_bcsv_layout_t layout = bcsv_reader_layout(reader);
    CHECK(bcsv_layout_column_count(layout) == g_cols);
    for (size_t c = 0; c < g_cols; ++c) {
        CHECK(strcmp(bcsv_layout_column_name(layout, c), g_names[c]) == 0);
        CHECK(bcsv_layout_column_type(layout, c) == (widened && g_types[c] >= BCSV_TYPE_FLOAT16 ? BCSV_TYPE_FLOAT : g_types[c]));
    }

    /* sequential, with the row getters and the visitor */
    bcsv_layout_t copy = bcsv_layout_clone(layout);
    size_t rows = 0;
    while (bcsv_reader_next(reader) && rows < g_rows) {
        const_bcsv_row_t row = bcsv_reader_row(reader);
        check_row(row, rows, widened);
        Bytes visited = {0}, expected = {0};
        bcsv_row_visit_const(row, 0, g_cols, collect_cell, &visited);
        collect_expected(&expected, copy, rows);
        CHECK(visited.size == expected.size && memcmp(visited.data, expected.data, visited.size) == 0);
        free(visited.data);
        free(expected.data);
        ++rows;
    }
    bcsv_layout_destroy(copy);
    CHECK(rows == g_rows);
    CHECK(bcsv_reader_error_msg(reader)[0] == '\0');

    /* by index, backwards */
    if (!stream) {
        CHECK(bcsv_reader_count_rows(reader) == g_rows);
        for (size_t r = g_rows; r-- > 0;) {
            CHECK(bcsv_reader_read(reader, r));
            check_row(bcsv_reader_row(reader), r, widened);
        }
    }
    bcsv_reader_close(reader);

    /* by column */
    CHECK(bcsv_reader_open(reader, path));
    check_columns(reader);
    bcsv_reader_close(reader);

    /* through a sampler that selects every column */
    CHECK(bcsv_reader_open(reader, path));
    bcsv_sampler_t sampler = bcsv_sampler_create(reader);
    CHECK(bcsv_sampler_set_selection(sampler, "X[0][*]"));
    for (rows = 0; bcsv_sampler_next(sampler) && rows < g_rows; ++rows) check_row(bcsv_sampler_row(sampler), rows, widened);
    CHECK(rows == g_rows);
    bcsv_sampler_destroy(sampler);
    bcsv_reader_destroy(reader);
}

/* ── Writers ───────────────────────────────────────────────────────── */

static bcsv_writer_t open_writer(bcsv_layout_t layout, const char* row_codec, const FileCodec* fc, int plain,
                                 const char* path) {
    const int stream = fc->name[0] == 's';
    bcsv_writer_t writer = bcsv_writer_create_ex(layout, row_codec);
    CHECK(bcsv_writer_set_creation_time(writer, CREATION_TIME));
    if (!plain) {
        bcsv_metadata_t header = header_pairs(), footer = footer_pairs();
        CHECK(bcsv_writer_set_metadata(writer, header));
        if (!stream) CHECK(bcsv_writer_set_footer_metadata(writer, footer));
        bcsv_metadata_destroy(header);
        bcsv_metadata_destroy(footer);
    }
    CHECK(bcsv_writer_open(writer, path, true, fc->level, 64, (bcsv_file_flags_t)fc->flags));
    return writer;
}

static void test_writers(const char* dir) {
    char out[800], fixture[800];
    bcsv_layout_t layout = make_layout();
    bcsv_test_path_join(out, sizeof(out), dir, "written.bcsv");
    for (int rc = 0; rc < 4; ++rc) {
        for (size_t f = 0; f < FILE_CODEC_COUNT; ++f) {
            const FileCodec* fc = &FILE_CODECS[f];
            for (int plain = 0; plain <= fc->plain; ++plain) {
                snprintf(context, sizeof(context), "write %s %s plain=%d", ROW_CODECS[rc], fc->name, plain);
                fixture_path(fixture, sizeof(fixture), ROW_CODECS[rc], fc->name, plain ? "_plain" : "");

                /* the writer's row with bcsv_writer_next(); a row of our own with bcsv_writer_write() */
                bcsv_writer_t writer = open_writer(layout, ROW_CODECS[rc], fc, plain, out);
                bcsv_row_t own = bcsv_row_create(layout);
                for (size_t r = 0; r < g_rows; ++r) {
                    if (r == FLUSH_AFTER) bcsv_writer_flush(writer);
                    if (plain) {
                        set_row(own, r);
                        CHECK(bcsv_writer_write(writer, own));
                    } else {
                        set_row(bcsv_writer_row(writer), r);
                        CHECK(bcsv_writer_next(writer));
                    }
                }
                bcsv_writer_close(writer);
                bcsv_writer_destroy(writer);
                bcsv_row_destroy(own);
                if (fc->same_bytes) check_same_file(out, fixture);
                check_file(out, fc->name[0] == 's', plain, 0);

                /* by column: what read_columns() gives of the fixture, written in two parts */
                if (plain) continue;
                snprintf(context, sizeof(context), "write_columns %s %s", ROW_CODECS[rc], fc->name);
                bcsv_reader_t reader = bcsv_reader_create();
                CHECK(bcsv_reader_open(reader, fixture));
                writer = open_writer(layout, ROW_CODECS[rc], fc, plain, out);
                void* bufs[MAX_COLS];
                char* strings[MAX_COLS][MAX_ROWS] = {{0}};
                for (size_t c = 0; c < g_cols; ++c) bufs[c] = malloc(MAX_ROWS * sizeof(uint64_t));
                size_t first = 0;
                for (size_t part = FLUSH_AFTER; first < g_rows; first += part, part = MAX_ROWS) {
                    const size_t n = bcsv_reader_read_columns(reader, bufs, g_cols, part);
                    CHECK(n > 0);
                    if (n == 0) break;
                    const void* in[MAX_COLS];
                    for (size_t c = 0; c < g_cols; ++c) {
                        in[c] = bufs[c];
                        if (g_types[c] != BCSV_TYPE_STRING) continue;
                        for (size_t i = 0; i < n; ++i) {
                            const char* s = bcsv_reader_column_string(reader, c, i);
                            free(strings[c][i]);
                            strings[c][i] = (char*)malloc(strlen(s) + 1);
                            strcpy(strings[c][i], s);
                        }
                        in[c] = strings[c];
                    }
                    if (first) bcsv_writer_flush(writer);
                    CHECK(bcsv_writer_write_columns(writer, in, g_cols, n));
                }
                bcsv_writer_close(writer);
                bcsv_writer_destroy(writer);
                bcsv_reader_destroy(reader);
                for (size_t c = 0; c < g_cols; ++c) {
                    free(bufs[c]);
                    for (size_t i = 0; i < MAX_ROWS; ++i) free(strings[c][i]);
                }
                if (fc->same_bytes) check_same_file(out, fixture);
                check_file(out, fc->name[0] == 's', plain, 0);
            }
        }
    }
    remove(out);
    bcsv_layout_destroy(layout);
}

static void test_fixtures_and_downgrade(const char* dir) {
    char out[800], input[800], fixture[800];
    bcsv_test_path_join(out, sizeof(out), dir, "v15.bcsv");
    for (int rc = 0; rc < 4; ++rc) {
        for (size_t f = 0; f < FILE_CODEC_COUNT; ++f) {
            const FileCodec* fc = &FILE_CODECS[f];
            for (int plain = 0; plain <= fc->plain; ++plain) {
                snprintf(context, sizeof(context), "read %s %s plain=%d", ROW_CODECS[rc], fc->name, plain);
                fixture_path(fixture, sizeof(fixture), ROW_CODECS[rc], fc->name, plain ? "_plain" : "");
                check_file(fixture, fc->name[0] == 's', plain, 0);
            }
        }

        snprintf(context, sizeof(context), "downgrade %s", ROW_CODECS[rc]);
        fixture_path(input, sizeof(input), ROW_CODECS[rc], "packet", "");
        fixture_path(fixture, sizeof(fixture), ROW_CODECS[rc], "", "_v15");
        bcsv_convert_options_t options = {0};
        options.struct_size = sizeof(options);
        options.target = BCSV_FORMAT_1_5;
        options.drop_metadata = true;
        options.widen_small_floats = true;
        options.overwrite = true;
        bcsv_convert_report_t report = {0};
        report.struct_size = sizeof(report);
        CHECK(bcsv_convert_file(input, out, &options, &report));
        CHECK(report.rows == g_rows);
        CHECK(report.change_count > 0);
        check_same_file(out, fixture);
        check_file(fixture, 0, 1, 1);
    }
    remove(out);
}

/* ── Golden files of released versions ─────────────────────────────── */

/* CRC-32 (IEEE, as zlib.crc32); start with 0. */
static uint32_t crc32_of(uint32_t crc, const Bytes* bytes) {
    crc = ~crc;
    for (size_t i = 0; i < bytes->size; ++i) {
        crc ^= (uint8_t)bytes->data[i];
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void hash_row(uint32_t* hash, const_bcsv_row_t row, const_bcsv_layout_t layout, Bytes* bytes) {
    bytes->size = 0;
    const size_t cols = bcsv_layout_column_count(layout);
    for (size_t c = 0; c < cols; ++c) append_cell(bytes, row, (int)c, bcsv_layout_column_type(layout, c));
    *hash = crc32_of(*hash, bytes);
}

static void check_sequential(const char* path, unsigned long long rows, uint32_t digest) {
    bcsv_reader_t reader = bcsv_reader_create();
    CHECK(bcsv_reader_open(reader, path));
    Bytes bytes = {0};
    uint32_t hash = 0;
    uint64_t n = 0;
    while (bcsv_reader_next(reader)) {
        hash_row(&hash, bcsv_reader_row(reader), bcsv_reader_layout(reader), &bytes);
        ++n;
    }
    CHECK(bcsv_reader_error_msg(reader)[0] == '\0');   /* also for the interrupted files */
    CHECK(n == rows);
    CHECK(hash == digest);
    free(bytes.data);
    bcsv_reader_destroy(reader);
}

static void check_golden_columns(const char* path, unsigned long long rows, uint32_t digest) {
    enum { CHUNK = 13 };
    bcsv_reader_t reader = bcsv_reader_create();
    CHECK(bcsv_reader_open(reader, path));
    bcsv_layout_t layout = bcsv_layout_clone(bcsv_reader_layout(reader));
    const size_t cols = bcsv_layout_column_count(layout);
    bcsv_row_t row = bcsv_row_create(layout);
    void** bufs = (void**)calloc(cols, sizeof(void*));
    for (size_t c = 0; c < cols; ++c) bufs[c] = calloc(CHUNK, sizeof(uint64_t));
    Bytes bytes = {0};
    uint32_t hash = 0;
    uint64_t total = 0;
    size_t n;
    while ((n = bcsv_reader_read_columns(reader, bufs, cols, CHUNK)) > 0) {
        for (size_t i = 0; i < n; ++i, ++total) {
            for (size_t c = 0; c < cols; ++c) {
                const int col = (int)c;
                switch (bcsv_layout_column_type(layout, c)) {
                    case BCSV_TYPE_BOOL:   bcsv_row_set_bool(row, col, ((const bool*)bufs[c])[i]); break;
                    case BCSV_TYPE_UINT8:  bcsv_row_set_uint8(row, col, ((const uint8_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_UINT16: bcsv_row_set_uint16(row, col, ((const uint16_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_UINT32: bcsv_row_set_uint32(row, col, ((const uint32_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_UINT64: bcsv_row_set_uint64(row, col, ((const uint64_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_INT8:   bcsv_row_set_int8(row, col, ((const int8_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_INT16:  bcsv_row_set_int16(row, col, ((const int16_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_INT32:  bcsv_row_set_int32(row, col, ((const int32_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_INT64:  bcsv_row_set_int64(row, col, ((const int64_t*)bufs[c])[i]); break;
                    case BCSV_TYPE_FLOAT:  bcsv_row_set_float(row, col, ((const float*)bufs[c])[i]); break;
                    case BCSV_TYPE_DOUBLE: bcsv_row_set_double(row, col, ((const double*)bufs[c])[i]); break;
                    case BCSV_TYPE_STRING: bcsv_row_set_string(row, col, bcsv_reader_column_string(reader, c, i)); break;
                    default:               CHECK(!"a golden file of 1.5 and earlier has no small floats"); break;
                }
            }
            hash_row(&hash, row, layout, &bytes);
        }
    }
    CHECK(total == rows);
    CHECK(hash == digest);
    free(bytes.data);
    for (size_t c = 0; c < cols; ++c) free(bufs[c]);
    free(bufs);
    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
    bcsv_reader_destroy(reader);
}

static void check_by_index(const char* path, unsigned long long rows, uint32_t digest) {
    bcsv_reader_t reader = bcsv_reader_create();
    CHECK(bcsv_reader_open(reader, path));
    Bytes bytes = {0};
    uint32_t hash = 0;
    for (uint64_t r = 0; r < rows; ++r) {
        if (!bcsv_reader_read(reader, (size_t)r)) { CHECK(!"read(index)"); break; }
        hash_row(&hash, bcsv_reader_row(reader), bcsv_reader_layout(reader), &bytes);
    }
    CHECK(hash == digest);
    free(bytes.data);
    bcsv_reader_destroy(reader);
}

static void test_golden(const char* dir) {
    char out[800], path[800];
    bcsv_test_path_join(out, sizeof(out), dir, "converted.bcsv");
    char* text = read_file(BCSV_MATRIX_DIR "/golden.tsv", NULL);
    char* cursor = text;
    int read = 0, refused = 0;
    while (*cursor) {
        char* line = cut(&cursor, '\n');
        const char* name = cut(&line, '\t');
        const char* first = cut(&line, '\t');
        if (!*name) continue;
        snprintf(context, sizeof(context), "golden %s", name);
        snprintf(path, sizeof(path), "%s/%s", BCSV_GOLDEN_DATA_DIR, name);
        bcsv_reader_t reader = bcsv_reader_create();
        if (strcmp(first, "refused") == 0) {
            CHECK(!bcsv_reader_open(reader, path));
            CHECK(strstr(bcsv_reader_error_msg(reader), "1.0") != NULL);
            bcsv_reader_destroy(reader);
            ++refused;
            continue;
        }
        CHECK(bcsv_reader_open(reader, path));
        const int stream = (bcsv_reader_file_flags(reader) & BCSV_FLAG_STREAM_MODE) != 0;
        bcsv_reader_destroy(reader);
        ++read;

        const unsigned long long rows = strtoull(first, NULL, 10);
        cut(&line, '\t');                                        /* the digest of whole strings */
        const uint32_t digest = (uint32_t)strtoul(cut(&line, '\t'), NULL, 16);   /* of C strings */
        check_sequential(path, rows, digest);
        check_golden_columns(path, rows, digest);
        if (!stream) check_by_index(path, rows, digest);

        /* to 1.5 and to 1.6 (K5) */
        for (int target = BCSV_FORMAT_1_6; target <= BCSV_FORMAT_1_5; ++target) {
            bcsv_convert_options_t options = {0};
            options.struct_size = sizeof(options);
            options.target = (bcsv_format_t)target;
            options.overwrite = true;
            CHECK(bcsv_convert_file(path, out, &options, NULL));
            check_sequential(out, rows, digest);
        }
    }
    CHECK(read > 100 && refused > 0);
    remove(out);
    free(text);
}

int main(void) {
    char dir[512];
    load_table();
    CHECK(g_cols == 17 && g_rows == 20);
    bcsv_test_unique_temp_dir(dir, sizeof(dir), "c_api_matrix");

    test_fixtures_and_downgrade(dir);
    test_writers(dir);
    test_golden(dir);

    BCSV_TEST_RMDIR(dir);
    free(g_text);
    printf("C API matrix: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
