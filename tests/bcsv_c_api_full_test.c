/*
 * Comprehensive test suite for the BCSV C API — Item 15
 * Tests all new and existing C API functions including:
 * - Version API
 * - Layout API (full coverage)
 * - Reader API (sequential + random access)
 * - Writer API (Flat, ZoH, Delta)
 * - CSV Reader/Writer API
 * - Row API (all 12 scalar types, vectorized arrays)
 * - Error handling
 * - Debug/utility functions
 * - Metadata, creation time and conversion (1.6)
 *
 * Pure C (.c) to verify header compatibility with C compilers.
 */

#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS   /* suppress C4996 for strncpy etc. */
#pragma warning(disable: 4127)  /* conditional expression is constant (do-while(0) macros) */
#endif

#include "../include/bcsv/bcsv_c_api.h"
#include "test_temp_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifndef _WIN32
#include <unistd.h>  /* alarm */
#endif
#ifdef _WIN32
#include <wchar.h>
#include <direct.h>  /* _mkdir */
#endif

/* ── Test infrastructure ───────────────────────────────────────────── */
static int tests_run    = 0;
static int tests_passed = 0;

#define TEST_ASSERT(cond, msg) do { \
    tests_run++; \
    if (cond) { tests_passed++; printf("  ✓ %s\n", msg); } \
    else      {                 printf("  ✗ FAIL: %s\n", msg); } \
} while(0)

#define TEST_ASSERT_EQ_INT(a, b, msg) TEST_ASSERT((a) == (b), msg)
#define TEST_ASSERT_EQ_STR(a, b, msg) TEST_ASSERT(strcmp((a),(b)) == 0, msg)
#define TEST_ASSERT_NEAR(a, b, eps, msg) TEST_ASSERT(fabs((double)(a) - (double)(b)) < (eps), msg)
#define TEST_START(name) printf("\n--- %s ---\n", name)

#define BCSV_TEST_MAX_TMP_FILES 128
static char g_tmp_dir[512];
static char g_tmp_paths[BCSV_TEST_MAX_TMP_FILES][768];
static int g_tmp_path_count = 0;

static void register_tmp_path(const char* path) {
    if (!path || !*path) return;
    for (int i = 0; i < g_tmp_path_count; ++i) {
        if (strcmp(g_tmp_paths[i], path) == 0) return;
    }
    if (g_tmp_path_count < BCSV_TEST_MAX_TMP_FILES) {
        snprintf(g_tmp_paths[g_tmp_path_count],
                 sizeof(g_tmp_paths[g_tmp_path_count]), "%s", path);
        ++g_tmp_path_count;
    }
}

static void ensure_tmp_dir(void) {
    bcsv_test_unique_temp_dir(g_tmp_dir, sizeof(g_tmp_dir), "c_api_full");
}

static void make_path(char* buf, size_t cap, const char* filename) {
    bcsv_test_path_join(buf, cap, g_tmp_dir, filename);
    register_tmp_path(buf);
}

static void cleanup_tmp_dir(void) {
    for (int i = 0; i < g_tmp_path_count; ++i) {
        bcsv_test_remove_file(g_tmp_paths[i]);
    }
    bcsv_test_remove_dir(g_tmp_dir);
    g_tmp_path_count = 0;
    g_tmp_dir[0] = '\0';
}

/* ── Version API Tests ─────────────────────────────────────────────── */
static void test_version_api(void) {
    TEST_START("Version API");

    const char* ver = bcsv_version();
    TEST_ASSERT(ver != NULL && strlen(ver) > 0, "bcsv_version returns non-empty string");

    int major = bcsv_version_major();
    int minor = bcsv_version_minor();
    int patch = bcsv_version_patch();
    TEST_ASSERT(major >= 1, "version major >= 1");
    TEST_ASSERT(minor >= 0, "version minor >= 0");
    TEST_ASSERT(patch >= 0, "version patch >= 0");

    /* Verify version string matches components; a release candidate adds "-rc.N" */
    char expected[32];
    const size_t len = (size_t)snprintf(expected, sizeof(expected), "%d.%d.%d", major, minor, patch);
    TEST_ASSERT(strncmp(ver, expected, len) == 0 &&
                (ver[len] == '\0' || strncmp(ver + len, "-rc.", 4) == 0),
                "version string matches components");
}

/* ── Layout API Extended Tests ─────────────────────────────────────── */
static void test_layout_extended(void) {
    TEST_START("Layout Extended API");

    bcsv_layout_t layout = bcsv_layout_create();
    TEST_ASSERT(layout != NULL, "Layout create");

    bcsv_layout_add_column(layout, 0, "flag",   BCSV_TYPE_BOOL);
    bcsv_layout_add_column(layout, 1, "u8",     BCSV_TYPE_UINT8);
    bcsv_layout_add_column(layout, 2, "u16",    BCSV_TYPE_UINT16);
    bcsv_layout_add_column(layout, 3, "u32",    BCSV_TYPE_UINT32);
    bcsv_layout_add_column(layout, 4, "u64",    BCSV_TYPE_UINT64);
    bcsv_layout_add_column(layout, 5, "i8",     BCSV_TYPE_INT8);
    bcsv_layout_add_column(layout, 6, "i16",    BCSV_TYPE_INT16);
    bcsv_layout_add_column(layout, 7, "i32",    BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 8, "i64",    BCSV_TYPE_INT64);
    bcsv_layout_add_column(layout, 9, "f32",    BCSV_TYPE_FLOAT);
    bcsv_layout_add_column(layout, 10, "f64",   BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 11, "str",   BCSV_TYPE_STRING);
    bcsv_layout_add_column(layout, 12, "flag2", BCSV_TYPE_BOOL);

    TEST_ASSERT_EQ_INT(bcsv_layout_column_count(layout), 13, "13 columns total");

    /* column_count_by_type */
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count_by_type(layout, BCSV_TYPE_BOOL), 2, "2 bool columns");
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count_by_type(layout, BCSV_TYPE_INT32), 1, "1 int32 column");
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count_by_type(layout, BCSV_TYPE_STRING), 1, "1 string column");
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count_by_type(layout, BCSV_TYPE_DOUBLE), 1, "1 double column");

    /* set_column_name */
    bool renamed = bcsv_layout_set_column_name(layout, 0, "renamed_flag");
    TEST_ASSERT(renamed, "set_column_name returns true");
    TEST_ASSERT_EQ_STR(bcsv_layout_column_name(layout, 0), "renamed_flag", "column name updated");

    /* set_column_type */
    bcsv_layout_set_column_type(layout, 1, BCSV_TYPE_INT32);
    TEST_ASSERT_EQ_INT(bcsv_layout_column_type(layout, 1), BCSV_TYPE_INT32, "column type changed to INT32");
    bcsv_layout_set_column_type(layout, 1, BCSV_TYPE_UINT8); /* restore */

    /* to_string */
    const char* str = bcsv_layout_to_string(layout);
    TEST_ASSERT(str != NULL && strlen(str) > 0, "layout_to_string returns non-empty");

    /* is_compatible */
    bcsv_layout_t layout2 = bcsv_layout_clone(layout);
    TEST_ASSERT(bcsv_layout_is_compatible(layout, layout2), "cloned layout is compatible");
    bcsv_layout_remove_column(layout2, 0);
    TEST_ASSERT(!bcsv_layout_is_compatible(layout, layout2), "modified layout is incompatible");

    /* clear */
    bcsv_layout_clear(layout2);
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count(layout2), 0, "cleared layout has 0 columns");

    /* assign */
    bcsv_layout_assign(layout2, layout);
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count(layout2), 13, "assigned layout has 13 columns");

    bcsv_layout_destroy(layout2);
    bcsv_layout_destroy(layout);
}

/* ── Row: All 12 scalar types ──────────────────────────────────────── */
static void test_row_all_types(void) {
    TEST_START("Row All 12 Scalar Types");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "bool",   BCSV_TYPE_BOOL);
    bcsv_layout_add_column(layout, 1, "u8",     BCSV_TYPE_UINT8);
    bcsv_layout_add_column(layout, 2, "u16",    BCSV_TYPE_UINT16);
    bcsv_layout_add_column(layout, 3, "u32",    BCSV_TYPE_UINT32);
    bcsv_layout_add_column(layout, 4, "u64",    BCSV_TYPE_UINT64);
    bcsv_layout_add_column(layout, 5, "i8",     BCSV_TYPE_INT8);
    bcsv_layout_add_column(layout, 6, "i16",    BCSV_TYPE_INT16);
    bcsv_layout_add_column(layout, 7, "i32",    BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 8, "i64",    BCSV_TYPE_INT64);
    bcsv_layout_add_column(layout, 9, "f32",    BCSV_TYPE_FLOAT);
    bcsv_layout_add_column(layout, 10, "f64",   BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 11, "str",   BCSV_TYPE_STRING);

    bcsv_row_t row = bcsv_row_create(layout);

    /* Set values */
    bcsv_row_set_bool  (row, 0, true);
    bcsv_row_set_uint8 (row, 1, 255);
    bcsv_row_set_uint16(row, 2, 65535);
    bcsv_row_set_uint32(row, 3, 4000000000u);
    bcsv_row_set_uint64(row, 4, 18000000000000000000ULL);
    bcsv_row_set_int8  (row, 5, -128);
    bcsv_row_set_int16 (row, 6, -32768);
    bcsv_row_set_int32 (row, 7, -2000000000);
    bcsv_row_set_int64 (row, 8, -9000000000000000000LL);
    bcsv_row_set_float (row, 9, 3.14f);
    bcsv_row_set_double(row, 10, 2.718281828459045);
    bcsv_row_set_string(row, 11, "hello world");

    /* Get and verify */
    TEST_ASSERT(bcsv_row_get_bool(row, 0) == true,                          "bool get/set");
    TEST_ASSERT(bcsv_row_get_uint8(row, 1) == 255,                          "uint8 get/set max");
    TEST_ASSERT(bcsv_row_get_uint16(row, 2) == 65535,                       "uint16 get/set max");
    TEST_ASSERT(bcsv_row_get_uint32(row, 3) == 4000000000u,                 "uint32 get/set");
    TEST_ASSERT(bcsv_row_get_uint64(row, 4) == 18000000000000000000ULL,     "uint64 get/set");
    TEST_ASSERT(bcsv_row_get_int8(row, 5) == -128,                          "int8 get/set min");
    TEST_ASSERT(bcsv_row_get_int16(row, 6) == -32768,                       "int16 get/set min");
    TEST_ASSERT(bcsv_row_get_int32(row, 7) == -2000000000,                  "int32 get/set");
    TEST_ASSERT(bcsv_row_get_int64(row, 8) == -9000000000000000000LL,       "int64 get/set");
    TEST_ASSERT_NEAR(bcsv_row_get_float(row, 9), 3.14f, 1e-6,              "float get/set");
    TEST_ASSERT_NEAR(bcsv_row_get_double(row, 10), 2.718281828459045, 1e-12,"double get/set");
    TEST_ASSERT_EQ_STR(bcsv_row_get_string(row, 11), "hello world",         "string get/set");

    /* row_to_string */
    const char* rs = bcsv_row_to_string(row);
    TEST_ASSERT(rs != NULL && strlen(rs) > 0, "row_to_string non-empty");

    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

/* ── Row: Vectorized arrays for all numeric types ──────────────────── */
/* Cells are read and written as float; columns and the visitor have the raw bits. */
static void append_bits(size_t col, bcsv_type_t type, const void* value, void* text) {
    const unsigned bits = type == BCSV_TYPE_FLOAT16 ? *(const uint16_t*)value : *(const uint8_t*)value;
    char* end = (char*)text + strlen((const char*)text);
    snprintf(end, 16, "%d:%d:%04X ", (int)col, (int)type, bits);
}

static void test_small_floats(void) {
    TEST_START("Small Floats");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "h", BCSV_TYPE_FLOAT16);
    bcsv_layout_add_column(layout, 1, "a", BCSV_TYPE_FLOAT8_E4M3);
    bcsv_layout_add_column(layout, 2, "b", BCSV_TYPE_FLOAT8_E5M2);
    bcsv_layout_add_column(layout, 3, "f", BCSV_TYPE_FLOAT);
    TEST_ASSERT_EQ_INT(bcsv_layout_column_count(layout), 4, "small float columns are added");
    TEST_ASSERT_EQ_INT(bcsv_layout_row_data_size(layout), 8, "row data size");

    bcsv_row_t row = bcsv_row_create(layout);
    bcsv_row_set_float16(row, 0, 1.0f / 3);
    bcsv_row_set_float8(row, 1, 1e6f);
    bcsv_row_set_float8(row, 2, 1e6f);
    TEST_ASSERT(bcsv_row_get_float16(row, 0) == 0.333251953125f, "float16 is rounded");
    TEST_ASSERT(isnan(bcsv_row_get_float8(row, 1)), "too large for E4M3: NaN");
    TEST_ASSERT(isinf(bcsv_row_get_float8(row, 2)), "too large for E5M2: infinity");
    bcsv_row_set_float8(row, 1, 3.25f);
    bcsv_row_set_float8(row, 2, -0.25f);
    TEST_ASSERT_EQ_STR(bcsv_last_error(), "", "no error");
    TEST_ASSERT(bcsv_row_get_double(row, 0) == 0.333251953125 && bcsv_row_get_double(row, 1) == 3.25 &&
                bcsv_row_get_double(row, 2) == -0.25, "get_double widens small floats");
    float out = 7;
    TEST_ASSERT(bcsv_row_try_get_float16(row, 0, &out) && out == 0.333251953125f, "try_get_float16");
    TEST_ASSERT(bcsv_row_try_get_float8(row, 1, &out) && out == 3.25f, "try_get_float8 E4M3");
    TEST_ASSERT(bcsv_row_try_get_float8(row, 2, &out) && out == -0.25f, "try_get_float8 E5M2");

    /* Every other type and every bad index is an error */
    const int not_float16[] = {1, 3, 4, -1}, not_float8[] = {0, 3, 4, -1};
    for (int i = 0; i < 4; ++i) {
        TEST_ASSERT(!bcsv_row_try_get_float16(row, not_float16[i], &out) && out == -0.25f, "try_get_float16 refuses");
        TEST_ASSERT(!bcsv_row_try_get_float8(row, not_float8[i], &out) && out == -0.25f, "try_get_float8 refuses");
        bcsv_row_set_float16(row, not_float16[i], 1.0f);
        TEST_ASSERT(strlen(bcsv_last_error()) > 0, "set_float16 refuses");
        bcsv_row_set_float8(row, not_float8[i], 1.0f);
        TEST_ASSERT(strlen(bcsv_last_error()) > 0, "set_float8 refuses");
    }
    TEST_ASSERT(!bcsv_row_try_get_float(row, 0, &out), "try_get_float stays strict");

    char visited[64] = "";
    bcsv_row_visit_const(row, 0, 3, append_bits, visited);
    TEST_ASSERT_EQ_STR(visited, "0:12:3555 1:13:0045 2:14:00B4 ", "visitor gets the raw bits");

    char path[768];
    make_path(path, sizeof(path), "small_floats.bcsv");
    const uint16_t half[2] = {0x3C00, 0x7E01};
    const uint8_t  e4m3[2] = {0x7F, 0x01}, e5m2[2] = {0xFC, 0x7D};
    const float    f[2]    = {1, 2};
    const void*    in[4]   = {half, e4m3, e5m2, f};
    bcsv_writer_t writer = bcsv_writer_create(layout);
    TEST_ASSERT(bcsv_writer_open(writer, path, true, 1, 64, BCSV_FLAG_NONE), "open for writing");
    TEST_ASSERT(bcsv_writer_write_columns(writer, in, 4, 2), "write columns");
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);

    uint16_t half_out[2] = {0};
    uint8_t  e4m3_out[2] = {0}, e5m2_out[2] = {0};
    float    f_out[2]    = {0};
    void*    buffers[4]  = {half_out, e4m3_out, e5m2_out, f_out};
    bcsv_reader_t reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, path), "open for reading");
    TEST_ASSERT_EQ_INT(bcsv_reader_read_columns(reader, buffers, 4, 2), 2, "read columns");
    TEST_ASSERT(memcmp(half, half_out, sizeof(half)) == 0 && memcmp(e4m3, e4m3_out, sizeof(e4m3)) == 0 &&
                memcmp(e5m2, e5m2_out, sizeof(e5m2)) == 0, "columns keep every bit");
    bcsv_reader_destroy(reader);
    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

static void test_row_vectorized_all_types(void) {
    TEST_START("Row Vectorized Arrays All Types");

    bcsv_layout_t layout = bcsv_layout_create();
    /* 3 columns of each numeric type for vectorized 3-element access */
    bcsv_layout_add_column(layout, 0, "b0", BCSV_TYPE_BOOL);
    bcsv_layout_add_column(layout, 1, "b1", BCSV_TYPE_BOOL);
    bcsv_layout_add_column(layout, 2, "b2", BCSV_TYPE_BOOL);
    bcsv_layout_add_column(layout, 3, "u8_0", BCSV_TYPE_UINT8);
    bcsv_layout_add_column(layout, 4, "u8_1", BCSV_TYPE_UINT8);
    bcsv_layout_add_column(layout, 5, "u8_2", BCSV_TYPE_UINT8);
    bcsv_layout_add_column(layout, 6, "u16_0", BCSV_TYPE_UINT16);
    bcsv_layout_add_column(layout, 7, "u16_1", BCSV_TYPE_UINT16);
    bcsv_layout_add_column(layout, 8, "u16_2", BCSV_TYPE_UINT16);
    bcsv_layout_add_column(layout, 9, "u32_0", BCSV_TYPE_UINT32);
    bcsv_layout_add_column(layout, 10, "u32_1", BCSV_TYPE_UINT32);
    bcsv_layout_add_column(layout, 11, "u32_2", BCSV_TYPE_UINT32);
    bcsv_layout_add_column(layout, 12, "u64_0", BCSV_TYPE_UINT64);
    bcsv_layout_add_column(layout, 13, "u64_1", BCSV_TYPE_UINT64);
    bcsv_layout_add_column(layout, 14, "u64_2", BCSV_TYPE_UINT64);
    bcsv_layout_add_column(layout, 15, "i8_0", BCSV_TYPE_INT8);
    bcsv_layout_add_column(layout, 16, "i8_1", BCSV_TYPE_INT8);
    bcsv_layout_add_column(layout, 17, "i8_2", BCSV_TYPE_INT8);
    bcsv_layout_add_column(layout, 18, "i16_0", BCSV_TYPE_INT16);
    bcsv_layout_add_column(layout, 19, "i16_1", BCSV_TYPE_INT16);
    bcsv_layout_add_column(layout, 20, "i16_2", BCSV_TYPE_INT16);
    bcsv_layout_add_column(layout, 21, "i32_0", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 22, "i32_1", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 23, "i32_2", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 24, "i64_0", BCSV_TYPE_INT64);
    bcsv_layout_add_column(layout, 25, "i64_1", BCSV_TYPE_INT64);
    bcsv_layout_add_column(layout, 26, "i64_2", BCSV_TYPE_INT64);
    bcsv_layout_add_column(layout, 27, "f0", BCSV_TYPE_FLOAT);
    bcsv_layout_add_column(layout, 28, "f1", BCSV_TYPE_FLOAT);
    bcsv_layout_add_column(layout, 29, "f2", BCSV_TYPE_FLOAT);
    bcsv_layout_add_column(layout, 30, "d0", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 31, "d1", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 32, "d2", BCSV_TYPE_DOUBLE);

    bcsv_row_t row = bcsv_row_create(layout);

    /* bool array */
    { bool src[3] = {true, false, true}; bool dst[3] = {false};
      bcsv_row_set_bool_array(row, 0, src, 3);
      bcsv_row_get_bool_array(row, 0, dst, 3);
      TEST_ASSERT(dst[0]==true && dst[1]==false && dst[2]==true, "bool array round-trip"); }

    /* uint8 array */
    { uint8_t src[3] = {10, 20, 30}; uint8_t dst[3] = {0};
      bcsv_row_set_uint8_array(row, 3, src, 3);
      bcsv_row_get_uint8_array(row, 3, dst, 3);
      TEST_ASSERT(dst[0]==10 && dst[1]==20 && dst[2]==30, "uint8 array round-trip"); }

    /* uint16 array */
    { uint16_t src[3] = {1000, 2000, 3000}; uint16_t dst[3] = {0};
      bcsv_row_set_uint16_array(row, 6, src, 3);
      bcsv_row_get_uint16_array(row, 6, dst, 3);
      TEST_ASSERT(dst[0]==1000 && dst[1]==2000 && dst[2]==3000, "uint16 array round-trip"); }

    /* uint32 array */
    { uint32_t src[3] = {100000, 200000, 300000}; uint32_t dst[3] = {0};
      bcsv_row_set_uint32_array(row, 9, src, 3);
      bcsv_row_get_uint32_array(row, 9, dst, 3);
      TEST_ASSERT(dst[0]==100000 && dst[1]==200000 && dst[2]==300000, "uint32 array round-trip"); }

    /* uint64 array */
    { uint64_t src[3] = {1000000000ULL, 2000000000ULL, 3000000000ULL}; uint64_t dst[3] = {0};
      bcsv_row_set_uint64_array(row, 12, src, 3);
      bcsv_row_get_uint64_array(row, 12, dst, 3);
      TEST_ASSERT(dst[0]==1000000000ULL && dst[1]==2000000000ULL && dst[2]==3000000000ULL, "uint64 array round-trip"); }

    /* int8 array */
    { int8_t src[3] = {-10, 0, 10}; int8_t dst[3] = {0};
      bcsv_row_set_int8_array(row, 15, src, 3);
      bcsv_row_get_int8_array(row, 15, dst, 3);
      TEST_ASSERT(dst[0]==-10 && dst[1]==0 && dst[2]==10, "int8 array round-trip"); }

    /* int16 array */
    { int16_t src[3] = {-1000, 0, 1000}; int16_t dst[3] = {0};
      bcsv_row_set_int16_array(row, 18, src, 3);
      bcsv_row_get_int16_array(row, 18, dst, 3);
      TEST_ASSERT(dst[0]==-1000 && dst[1]==0 && dst[2]==1000, "int16 array round-trip"); }

    /* int32 array */
    { int32_t src[3] = {-100000, 0, 100000}; int32_t dst[3] = {0};
      bcsv_row_set_int32_array(row, 21, src, 3);
      bcsv_row_get_int32_array(row, 21, dst, 3);
      TEST_ASSERT(dst[0]==-100000 && dst[1]==0 && dst[2]==100000, "int32 array round-trip"); }

    /* int64 array */
    { int64_t src[3] = {-1000000000LL, 0, 1000000000LL}; int64_t dst[3] = {0};
      bcsv_row_set_int64_array(row, 24, src, 3);
      bcsv_row_get_int64_array(row, 24, dst, 3);
      TEST_ASSERT(dst[0]==-1000000000LL && dst[1]==0 && dst[2]==1000000000LL, "int64 array round-trip"); }

    /* float array (3D coordinates) */
    { float src[3] = {1.5f, 2.5f, 3.5f}; float dst[3] = {0};
      bcsv_row_set_float_array(row, 27, src, 3);
      bcsv_row_get_float_array(row, 27, dst, 3);
      TEST_ASSERT(dst[0]==1.5f && dst[1]==2.5f && dst[2]==3.5f, "float array round-trip (3D)"); }

    /* double array (3D coordinates) */
    { double src[3] = {1.1, 2.2, 3.3}; double dst[3] = {0};
      bcsv_row_set_double_array(row, 30, src, 3);
      bcsv_row_get_double_array(row, 30, dst, 3);
      TEST_ASSERT_NEAR(dst[0], 1.1, 1e-12, "double array[0] round-trip");
      TEST_ASSERT_NEAR(dst[1], 2.2, 1e-12, "double array[1] round-trip");
      TEST_ASSERT_NEAR(dst[2], 3.3, 1e-12, "double array[2] round-trip"); }

    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

/* ── Row: String edge cases ────────────────────────────────────────── */
static void test_row_string_edge_cases(void) {
    TEST_START("Row String Edge Cases");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "s", BCSV_TYPE_STRING);
    bcsv_row_t row = bcsv_row_create(layout);

    /* empty string */
    bcsv_row_set_string(row, 0, "");
    TEST_ASSERT_EQ_STR(bcsv_row_get_string(row, 0), "", "empty string");

    /* string with special characters */
    bcsv_row_set_string(row, 0, "hello\nworld\ttab");
    TEST_ASSERT_EQ_STR(bcsv_row_get_string(row, 0), "hello\nworld\ttab", "string with newline/tab");

    /* string with quotes */
    bcsv_row_set_string(row, 0, "say \"hello\"");
    TEST_ASSERT_EQ_STR(bcsv_row_get_string(row, 0), "say \"hello\"", "string with quotes");

    /* long string (1000 chars) */
    {
        char long_str[1001];
        memset(long_str, 'X', 1000);
        long_str[1000] = '\0';
        bcsv_row_set_string(row, 0, long_str);
        TEST_ASSERT_EQ_STR(bcsv_row_get_string(row, 0), long_str, "1000-char string");
    }

    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

/* ── Helper: create standard test layout ───────────────────────────── */
static bcsv_layout_t create_test_layout(void) {
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",    BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "value", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "name",  BCSV_TYPE_STRING);
    bcsv_layout_add_column(layout, 3, "flag",  BCSV_TYPE_BOOL);
    bcsv_layout_add_column(layout, 4, "x",     BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 5, "y",     BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 6, "z",     BCSV_TYPE_DOUBLE);
    return layout;
}

static void fill_test_row(bcsv_row_t row, int i) {
    bcsv_row_set_int32 (row, 0, i);
    bcsv_row_set_double(row, 1, i * 1.5);
    char name[32]; snprintf(name, sizeof(name), "row_%d", i);
    bcsv_row_set_string(row, 2, name);
    bcsv_row_set_bool  (row, 3, (i % 2) == 0);
    bcsv_row_set_double(row, 4, i * 0.1);
    bcsv_row_set_double(row, 5, i * 0.2);
    bcsv_row_set_double(row, 6, i * 0.3);
}

static void verify_test_row(const_bcsv_row_t row, int i) {
    char msg[64];

    snprintf(msg, sizeof(msg), "  row %d: id", i);
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(row, 0), i, msg);

    snprintf(msg, sizeof(msg), "  row %d: value", i);
    TEST_ASSERT_NEAR(bcsv_row_get_double(row, 1), i*1.5, 1e-9, msg);

    snprintf(msg, sizeof(msg), "  row %d: name", i);
    char expected_name[32]; snprintf(expected_name, sizeof(expected_name), "row_%d", i);
    TEST_ASSERT_EQ_STR(bcsv_row_get_string(row, 2), expected_name, msg);

    snprintf(msg, sizeof(msg), "  row %d: flag", i);
    TEST_ASSERT(bcsv_row_get_bool(row, 3) == ((i%2)==0), msg);
}

/* ── Write & read back helper (generic for Flat/ZoH/Delta) ─────────── */
enum WriterType { WT_FLAT, WT_ZOH, WT_DELTA };

static void test_writer_reader_roundtrip(enum WriterType wt, const char* label, int num_rows) {
    char section[64];
    snprintf(section, sizeof(section), "%s Writer/Reader Round-Trip (%d rows)", label, num_rows);
    TEST_START(section);

    bcsv_layout_t layout = create_test_layout();

    /* Create writer */
    bcsv_writer_t writer = NULL;
    switch (wt) {
        case WT_FLAT:  writer = bcsv_writer_create(layout);       break;
        case WT_ZOH:   writer = bcsv_writer_create_zoh(layout);   break;
        case WT_DELTA: writer = bcsv_writer_create_delta(layout);  break;
    }
    TEST_ASSERT(writer != NULL, "writer created");

    char filepath[256];
    char filename[64];
    snprintf(filename, sizeof(filename), "test_%s_%d.bcsv", label, num_rows);
    make_path(filepath, sizeof(filepath), filename);

    bcsv_file_flags_t flags = BCSV_FLAG_NONE;
    bool ok = bcsv_writer_open(writer, filepath, true, 1, 64, flags);
    TEST_ASSERT(ok, "writer opened");
    TEST_ASSERT(bcsv_writer_is_open(writer), "writer is_open");

    bcsv_row_t row = bcsv_writer_row(writer);
    TEST_ASSERT(row != NULL, "writer row accessible");

    for (int i = 0; i < num_rows; ++i) {
        fill_test_row(row, i);
        ok = bcsv_writer_next(writer);
        TEST_ASSERT(ok, "write row");
    }

    TEST_ASSERT_EQ_INT((int)bcsv_writer_index(writer), num_rows, "writer index matches");
    bcsv_writer_close(writer);

    /* Read back */
    bcsv_reader_t reader = bcsv_reader_create();
    ok = bcsv_reader_open(reader, filepath);
    TEST_ASSERT(ok, "reader opened");
    TEST_ASSERT(bcsv_reader_is_open(reader), "reader is_open");

    /* Check layout */
    const_bcsv_layout_t rlayout = bcsv_reader_layout(reader);
    TEST_ASSERT_EQ_INT((int)bcsv_layout_column_count(rlayout), 7, "reader layout has 7 columns");

    /* Sequential read */
    int count = 0;
    while (bcsv_reader_next(reader)) {
        const_bcsv_row_t rrow = bcsv_reader_row(reader);
        verify_test_row(rrow, count);

        /* Verify vectorized 3D coordinate read */
        if (count < 3) { /* only first few to keep output manageable */
            double xyz[3] = {0};
            bcsv_row_get_double_array(rrow, 4, xyz, 3);
            char vmsg[64];
            snprintf(vmsg, sizeof(vmsg), "  row %d: xyz vector", count);
            TEST_ASSERT_NEAR(xyz[0], count*0.1, 1e-9, vmsg);
        }
        count++;
    }
    TEST_ASSERT_EQ_INT(count, num_rows, "read all rows");

    /* Row count from footer */
    size_t rc = bcsv_reader_count_rows(reader);
    TEST_ASSERT_EQ_INT((int)rc, num_rows, "count_rows matches");

    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── Random access read ────────────────────────────────────────────── */
static void test_random_access(void) {
    TEST_START("Random Access Read");

    int num_rows = 100;
    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create(layout);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_random_access.bcsv");

    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    bcsv_row_t row = bcsv_writer_row(writer);
    for (int i = 0; i < num_rows; ++i) {
        fill_test_row(row, i);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);

    /* Read specific indices */
    bool ok = bcsv_reader_read(reader, 0);
    TEST_ASSERT(ok, "read index 0");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_reader_row(reader), 0), 0, "row 0 id=0");

    ok = bcsv_reader_read(reader, 50);
    TEST_ASSERT(ok, "read index 50");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_reader_row(reader), 0), 50, "row 50 id=50");

    ok = bcsv_reader_read(reader, 99);
    TEST_ASSERT(ok, "read index 99");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_reader_row(reader), 0), 99, "row 99 id=99");

    /* Read backwards */
    ok = bcsv_reader_read(reader, 10);
    TEST_ASSERT(ok, "read index 10 (backwards)");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_reader_row(reader), 0), 10, "row 10 id=10");

    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── Writer write (external row) ───────────────────────────────────── */
static void test_writer_write_external_row(void) {
    TEST_START("Writer write(external row)");

    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create(layout);
    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_write_ext.bcsv");
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);

    /* Create an external row and write it */
    bcsv_row_t ext_row = bcsv_row_create(layout);
    fill_test_row(ext_row, 42);
    bool ok = bcsv_writer_write(writer, ext_row);
    TEST_ASSERT(ok, "writer_write(external row) succeeds");
    TEST_ASSERT_EQ_INT((int)bcsv_writer_index(writer), 1, "writer index is 1 after write");

    bcsv_writer_close(writer);

    /* Read back */
    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);
    TEST_ASSERT(bcsv_reader_next(reader), "read external row");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_reader_row(reader), 0), 42, "external row id=42");
    bcsv_reader_close(reader);

    bcsv_reader_destroy(reader);
    bcsv_row_destroy(ext_row);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── Reader/Writer error_msg and compression_level ─────────────────── */
static void test_error_msg_and_compression(void) {
    TEST_START("Error Msg & Compression Level");

    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create(layout);

    /* Before open, error_msg should be empty */
    const char* emsg = bcsv_writer_error_msg(writer);
    TEST_ASSERT(emsg != NULL, "writer error_msg not NULL before open");

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_errmsg.bcsv");
    bcsv_writer_open(writer, filepath, true, 3, 64, BCSV_FLAG_NONE);

    uint8_t wlevel = bcsv_writer_compression_level(writer);
    TEST_ASSERT(wlevel > 0, "writer compression_level > 0");

    fill_test_row(bcsv_writer_row(writer), 1);
    bcsv_writer_next(writer);
    bcsv_writer_close(writer);

    /* Reader */
    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);

    uint8_t rlevel = bcsv_reader_compression_level(reader);
    TEST_ASSERT(rlevel > 0, "reader compression_level > 0");

    const char* rmsg = bcsv_reader_error_msg(reader);
    TEST_ASSERT(rmsg != NULL, "reader error_msg not NULL");

    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── Reader open_ex (with rebuild_footer) ──────────────────────────── */
static void test_reader_open_ex(void) {
    TEST_START("Reader open_ex");

    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create(layout);
    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_open_ex.bcsv");
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    fill_test_row(bcsv_writer_row(writer), 1);
    bcsv_writer_next(writer);
    bcsv_writer_close(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    bool ok = bcsv_reader_open_ex(reader, filepath, false);
    TEST_ASSERT(ok, "open_ex with rebuild_footer=false");
    TEST_ASSERT_EQ_INT((int)bcsv_reader_count_rows(reader), 1, "row count = 1");
    bcsv_reader_close(reader);

    /* With rebuild */
    ok = bcsv_reader_open_ex(reader, filepath, true);
    TEST_ASSERT(ok, "open_ex with rebuild_footer=true");
    bcsv_reader_close(reader);

    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── Plain open of a stream-mode file ────────────────────────────────
 * Stream files have no footer by design; up to 1.5.26 bcsv_reader_open()
 * refused them and only open_ex(..., true) read them. */
static void test_reader_open_stream_file(void) {
    TEST_START("Reader open on a stream-mode file");

    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create(layout);
    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_open_stream.bcsv");
    TEST_ASSERT(bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_STREAM_MODE), "write a stream file");
    for (int i = 0; i < 3; ++i) {
        fill_test_row(bcsv_writer_row(writer), i);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, filepath), "open succeeds");
    TEST_ASSERT_EQ_INT((int)bcsv_reader_count_rows(reader), 3, "row count = 3");
    int rows = 0;
    while (bcsv_reader_next(reader)) ++rows;
    TEST_ASSERT_EQ_INT(rows, 3, "sequential read delivers every row");
    bcsv_reader_close(reader);

    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── Reader open_ex on a file whose writer never reached close() ─────
 * 1.5.24: the footer rebuild never returned (and grew without bound) on a
 * file without a footer. Up to 1.5.27 bcsv_reader_open() refused such a file, and
 * bcsv_reader_next() reported an error at the cut packet. An interrupted file is
 * normal: it opens, delivers its complete rows and ends without an error. */
static void test_reader_open_ex_unclosed(void) {
    TEST_START("Reader open_ex on an unclosed (cut) file");

    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create_delta(layout);
    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_open_ex_unclosed.bcsv");
    const int num_rows = 20000;
    bool ok = bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_BATCH_COMPRESS);
    TEST_ASSERT(ok, "writer opened");
    for (int i = 0; i < num_rows; ++i) {
        fill_test_row(bcsv_writer_row(writer), i);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);

    /* Keep the first two thirds: no footer, a cut last packet. */
    FILE* f = fopen(filepath, "rb");
    TEST_ASSERT(f != NULL, "reopen written file");
    if (!f) { bcsv_writer_destroy(writer); bcsv_layout_destroy(layout); return; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    long keep = size * 2 / 3;
    char* buf = (char*)malloc((size_t)keep);
    size_t got = fread(buf, 1, (size_t)keep, f);
    fclose(f);
    f = fopen(filepath, "wb");
    fwrite(buf, 1, got, f);
    fclose(f);
    free(buf);

    bcsv_reader_t reader = bcsv_reader_create();
    ok = bcsv_reader_open(reader, filepath);
    TEST_ASSERT(ok, "open accepts a file without footer");
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "and reports no error");
    const size_t opened_rows = bcsv_reader_count_rows(reader);
    bcsv_reader_close(reader);

#ifndef _WIN32
    alarm(60);   /* a regression must end the test, not hang it */
#endif
    ok = bcsv_reader_open_ex(reader, filepath, true);
#ifndef _WIN32
    alarm(0);
#endif
    TEST_ASSERT(ok, "open_ex with rebuild_footer=true returns");
    size_t indexed = bcsv_reader_count_rows(reader);
    TEST_ASSERT(indexed == opened_rows, "open and open_ex count the same rows");
    TEST_ASSERT(indexed > 0 && indexed < (size_t)num_rows, "rebuilt index holds the complete packets");
    TEST_ASSERT(bcsv_reader_read(reader, indexed - 1), "last indexed row readable");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_reader_row(reader), 0), (int)indexed - 1, "last indexed row is right");
    TEST_ASSERT(!bcsv_reader_read(reader, indexed), "row past the index refused");
    bcsv_reader_close(reader);

    /* Read sequentially, the same file delivers exactly those rows. */
    ok = bcsv_reader_open(reader, filepath);
    TEST_ASSERT(ok, "sequential open");
    size_t seq = 0;
    while (bcsv_reader_next(reader)) {
        if (bcsv_row_get_int32(bcsv_reader_row(reader), 0) != (int)seq) break;
        ++seq;
    }
    TEST_ASSERT_EQ_INT((int)seq, (int)indexed, "sequential rows == rebuilt row count");
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "the end of an interrupted file is no error");
    bcsv_reader_close(reader);

    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── CSV Writer/Reader Round-Trip ──────────────────────────────────── */
static void test_csv_roundtrip(void) {
    TEST_START("CSV Writer/Reader Round-Trip");

    int num_rows = 50;
    bcsv_layout_t layout = create_test_layout();

    /* Write CSV */
    bcsv_csv_writer_t cw = bcsv_csv_writer_create(layout, ',', '.');
    TEST_ASSERT(cw != NULL, "csv_writer created");

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_csv.csv");

    bool ok = bcsv_csv_writer_open(cw, filepath, true, true);
    TEST_ASSERT(ok, "csv_writer opened");
    TEST_ASSERT(bcsv_csv_writer_is_open(cw), "csv_writer is_open");

    bcsv_row_t row = bcsv_csv_writer_row(cw);
    TEST_ASSERT(row != NULL, "csv_writer row accessible");

    for (int i = 0; i < num_rows; ++i) {
        fill_test_row(row, i);
        ok = bcsv_csv_writer_next(cw);
        TEST_ASSERT(ok, "csv write row");
    }
    TEST_ASSERT_EQ_INT((int)bcsv_csv_writer_index(cw), num_rows, "csv_writer index");
    bcsv_csv_writer_close(cw);

    /* Read CSV */
    bcsv_csv_reader_t cr = bcsv_csv_reader_create(layout, ',', '.');
    TEST_ASSERT(cr != NULL, "csv_reader created");

    ok = bcsv_csv_reader_open(cr, filepath, true);
    TEST_ASSERT(ok, "csv_reader opened");
    TEST_ASSERT(bcsv_csv_reader_is_open(cr), "csv_reader is_open");

    int count = 0;
    while (bcsv_csv_reader_next(cr)) {
        const_bcsv_row_t rrow = bcsv_csv_reader_row(cr);
        /* Verify id */
        TEST_ASSERT_EQ_INT(bcsv_row_get_int32(rrow, 0), count, "csv row id");
        count++;
    }
    TEST_ASSERT_EQ_INT(count, num_rows, "csv read all rows");
    TEST_ASSERT(bcsv_csv_reader_file_line(cr) > 0, "csv file_line > 0");

    const char* cerr = bcsv_csv_reader_error_msg(cr);
    TEST_ASSERT(cerr != NULL, "csv_reader error_msg not NULL");

    bcsv_csv_reader_close(cr);
    bcsv_csv_reader_destroy(cr);
    bcsv_csv_writer_destroy(cw);
    bcsv_layout_destroy(layout);
}

/* ── CSV with custom delimiter ─────────────────────────────────────── */
static void test_csv_delimiter(void) {
    TEST_START("CSV with Semicolon Delimiter");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",  BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "val", BCSV_TYPE_DOUBLE);

    bcsv_csv_writer_t cw = bcsv_csv_writer_create(layout, ';', ',');
    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_csv_delim.csv");
    bcsv_csv_writer_open(cw, filepath, true, true);

    bcsv_row_t row = bcsv_csv_writer_row(cw);
    bcsv_row_set_int32(row, 0, 1);
    bcsv_row_set_double(row, 1, 3.14);
    bcsv_csv_writer_next(cw);
    bcsv_csv_writer_close(cw);

    /* Read back with same delimiters */
    bcsv_csv_reader_t cr = bcsv_csv_reader_create(layout, ';', ',');
    bool ok = bcsv_csv_reader_open(cr, filepath, true);
    TEST_ASSERT(ok, "csv_reader opened with semicolon");
    TEST_ASSERT(bcsv_csv_reader_next(cr), "read semicolon csv row");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_csv_reader_row(cr), 0), 1, "semicolon csv id=1");
    TEST_ASSERT_NEAR(bcsv_row_get_double(bcsv_csv_reader_row(cr), 1), 3.14, 1e-2, "semicolon csv val");

    bcsv_csv_reader_close(cr);
    bcsv_csv_reader_destroy(cr);
    bcsv_csv_writer_destroy(cw);
    bcsv_layout_destroy(layout);
}

/* ── CSV Accessor functions (filename, layout, index, error_msg) ───── */
static void test_csv_accessors(void) {
    TEST_START("CSV Accessor Functions (filename, layout, index, error_msg)");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",  BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "val", BCSV_TYPE_DOUBLE);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_csv_accessors.csv");

    /* CSV Writer accessors */
    bcsv_csv_writer_t cw = bcsv_csv_writer_create(layout, ',', '.');
    bcsv_csv_writer_open(cw, filepath, true, true);

    /* csv_writer_filename */
#ifdef _WIN32
    const wchar_t* wfn = bcsv_csv_writer_filename(cw);
    TEST_ASSERT(wfn != NULL && wcslen(wfn) > 0, "csv_writer_filename non-empty");
    TEST_ASSERT(wcsstr(wfn, L"test_csv_accessors.csv") != NULL, "csv_writer_filename contains expected name");
#else
    const char* wfn = bcsv_csv_writer_filename(cw);
    TEST_ASSERT(wfn != NULL && strlen(wfn) > 0, "csv_writer_filename non-empty");
    TEST_ASSERT(strstr(wfn, "test_csv_accessors.csv") != NULL, "csv_writer_filename contains expected name");
#endif

    /* csv_writer_layout */
    const_bcsv_layout_t wlayout = bcsv_csv_writer_layout(cw);
    TEST_ASSERT(wlayout != NULL, "csv_writer_layout non-NULL");
    TEST_ASSERT_EQ_INT((int)bcsv_layout_column_count(wlayout), 2, "csv_writer_layout has 2 columns");

    /* csv_writer_error_msg (should be empty/non-NULL on no error) */
    const char* werr = bcsv_csv_writer_error_msg(cw);
    TEST_ASSERT(werr != NULL, "csv_writer_error_msg non-NULL");

    /* Write some rows */
    bcsv_row_t row = bcsv_csv_writer_row(cw);
    for (int i = 0; i < 5; ++i) {
        bcsv_row_set_int32(row, 0, i);
        bcsv_row_set_double(row, 1, i * 1.5);
        bcsv_csv_writer_next(cw);
    }
    bcsv_csv_writer_close(cw);

    /* CSV Reader accessors */
    bcsv_csv_reader_t cr = bcsv_csv_reader_create(layout, ',', '.');
    bcsv_csv_reader_open(cr, filepath, true);

    /* csv_reader_filename */
#ifdef _WIN32
    const wchar_t* rfn = bcsv_csv_reader_filename(cr);
    TEST_ASSERT(rfn != NULL && wcslen(rfn) > 0, "csv_reader_filename non-empty");
    TEST_ASSERT(wcsstr(rfn, L"test_csv_accessors.csv") != NULL, "csv_reader_filename contains expected name");
#else
    const char* rfn = bcsv_csv_reader_filename(cr);
    TEST_ASSERT(rfn != NULL && strlen(rfn) > 0, "csv_reader_filename non-empty");
    TEST_ASSERT(strstr(rfn, "test_csv_accessors.csv") != NULL, "csv_reader_filename contains expected name");
#endif

    /* csv_reader_layout */
    const_bcsv_layout_t rlayout = bcsv_csv_reader_layout(cr);
    TEST_ASSERT(rlayout != NULL, "csv_reader_layout non-NULL");
    TEST_ASSERT_EQ_INT((int)bcsv_layout_column_count(rlayout), 2, "csv_reader_layout has 2 columns");

    /* csv_reader_index (before read should be 0) */
    TEST_ASSERT_EQ_INT((int)bcsv_csv_reader_index(cr), 0, "csv_reader_index starts at 0");

    /* Read rows and check index progression */
    TEST_ASSERT(bcsv_csv_reader_next(cr), "csv_reader read first row");
    TEST_ASSERT_EQ_INT((int)bcsv_csv_reader_index(cr), 1, "csv_reader_index is 1 after first read");

    TEST_ASSERT(bcsv_csv_reader_next(cr), "csv_reader read second row");
    TEST_ASSERT_EQ_INT((int)bcsv_csv_reader_index(cr), 2, "csv_reader_index is 2 after second read");

    /* Read remaining rows */
    while (bcsv_csv_reader_next(cr)) { /* consume */ }
    TEST_ASSERT_EQ_INT((int)bcsv_csv_reader_index(cr), 5, "csv_reader_index is 5 after all reads");

    bcsv_csv_reader_close(cr);
    bcsv_csv_reader_destroy(cr);
    bcsv_csv_writer_destroy(cw);
    bcsv_layout_destroy(layout);
}

/* ── CSV write external row ────────────────────────────────────────── */
static void test_csv_write_external_row(void) {
    TEST_START("CSV Writer write(external row)");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id", BCSV_TYPE_INT32);

    bcsv_csv_writer_t cw = bcsv_csv_writer_create(layout, ',', '.');
    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_csv_ext.csv");
    bcsv_csv_writer_open(cw, filepath, true, true);

    bcsv_row_t ext_row = bcsv_row_create(layout);
    bcsv_row_set_int32(ext_row, 0, 99);
    bool ok = bcsv_csv_writer_write(cw, ext_row);
    TEST_ASSERT(ok, "csv_writer_write(external) succeeds");
    bcsv_csv_writer_close(cw);

    bcsv_csv_reader_t cr = bcsv_csv_reader_create(layout, ',', '.');
    bcsv_csv_reader_open(cr, filepath, true);
    TEST_ASSERT(bcsv_csv_reader_next(cr), "csv read external row");
    TEST_ASSERT_EQ_INT(bcsv_row_get_int32(bcsv_csv_reader_row(cr), 0), 99, "csv ext id=99");
    bcsv_csv_reader_close(cr);

    bcsv_csv_reader_destroy(cr);
    bcsv_row_destroy(ext_row);
    bcsv_csv_writer_destroy(cw);
    bcsv_layout_destroy(layout);
}

/* ── Error handling: NULL handles ──────────────────────────────────── */
static void test_null_handles(void) {
    TEST_START("NULL Handle Safety");

    /* All of these should not crash */
    bcsv_layout_destroy(NULL);
    bcsv_reader_destroy(NULL);
    bcsv_writer_destroy(NULL);
    bcsv_row_destroy(NULL);
    bcsv_sampler_destroy(NULL);
    TEST_ASSERT(true, "destroy(NULL) doesn't crash");

    TEST_ASSERT(bcsv_layout_clone(NULL) == NULL, "clone(NULL) returns NULL");
    TEST_ASSERT(bcsv_layout_column_count(NULL) == 0, "column_count(NULL) returns 0");
    TEST_ASSERT(bcsv_row_create(NULL) == NULL, "row_create(NULL) returns NULL");
    TEST_ASSERT(bcsv_row_clone(NULL) == NULL, "row_clone(NULL) returns NULL");

    TEST_ASSERT(bcsv_reader_open(NULL, "x") == false, "reader_open(NULL) returns false");
    TEST_ASSERT(bcsv_reader_is_open(NULL) == false, "reader_is_open(NULL) returns false");
    TEST_ASSERT(bcsv_reader_next(NULL) == false, "reader_next(NULL) returns false");
    TEST_ASSERT(bcsv_reader_read(NULL, 0) == false, "reader_read(NULL) returns false");

    TEST_ASSERT(bcsv_writer_open(NULL, "x", false, 1, 64, BCSV_FLAG_NONE) == false, "writer_open(NULL) returns false");
    TEST_ASSERT(bcsv_writer_next(NULL) == false, "writer_next(NULL) returns false");
    TEST_ASSERT(bcsv_writer_write(NULL, NULL) == false, "writer_write(NULL) returns false");

    /* Sampler NULL safety */
    TEST_ASSERT(bcsv_sampler_create(NULL) == NULL, "sampler_create(NULL) returns NULL");
    TEST_ASSERT(bcsv_sampler_set_conditional(NULL, "x") == false, "sampler_set_conditional(NULL) returns false");
    TEST_ASSERT(bcsv_sampler_set_selection(NULL, "x") == false, "sampler_set_selection(NULL) returns false");
    TEST_ASSERT(bcsv_sampler_next(NULL) == false, "sampler_next(NULL) returns false");
    TEST_ASSERT(bcsv_sampler_row(NULL) == NULL, "sampler_row(NULL) returns NULL");
    TEST_ASSERT(bcsv_sampler_output_layout(NULL) == NULL, "sampler_output_layout(NULL) returns NULL");

    /* Row column_count / visit NULL safety */
    TEST_ASSERT(bcsv_row_column_count(NULL) == 0, "row_column_count(NULL) returns 0");

    /* bcsv_last_error should have something after NULL handle calls */
    const char* err = bcsv_last_error();
    TEST_ASSERT(err != NULL && strlen(err) > 0, "bcsv_last_error reports NULL handle");

    /* bcsv_clear_last_error should reset the error state */
    bcsv_clear_last_error();
    err = bcsv_last_error();
    TEST_ASSERT(err != NULL && strlen(err) == 0, "bcsv_clear_last_error resets to empty");
}

/* ── Row column_count ──────────────────────────────────────────────── */
static void test_row_column_count(void) {
    TEST_START("Row column_count");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "a", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "b", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "c", BCSV_TYPE_STRING);

    bcsv_row_t row = bcsv_row_create(layout);
    TEST_ASSERT_EQ_INT((int)bcsv_row_column_count(row), 3, "row_column_count = 3");

    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

/* ── Row Visit API ─────────────────────────────────────────────────── */
struct VisitResult {
    size_t count;
    int32_t int_val;
    double  dbl_val;
    char    str_val[64];
    bool    bool_val;
    bcsv_type_t types[4];
};

static void visit_cb(size_t col_index, bcsv_type_t col_type, const void* value, void* user_data) {
    (void)col_index;
    struct VisitResult* r = (struct VisitResult*)user_data;
    r->types[r->count] = col_type;
    switch (col_type) {
        case BCSV_TYPE_INT32:  r->int_val = *(const int32_t*)value; break;
        case BCSV_TYPE_DOUBLE: r->dbl_val = *(const double*)value; break;
        case BCSV_TYPE_STRING: strncpy(r->str_val, (const char*)value, sizeof(r->str_val)-1); r->str_val[sizeof(r->str_val)-1]='\0'; break;
        case BCSV_TYPE_BOOL:   r->bool_val = *(const bool*)value; break;
        default: break;
    }
    r->count++;
}

static void test_row_visit_const(void) {
    TEST_START("Row Visit Const API");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",   BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "val",  BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "name", BCSV_TYPE_STRING);
    bcsv_layout_add_column(layout, 3, "flag", BCSV_TYPE_BOOL);

    bcsv_row_t row = bcsv_row_create(layout);
    bcsv_row_set_int32 (row, 0, 42);
    bcsv_row_set_double(row, 1, 3.14);
    bcsv_row_set_string(row, 2, "hello");
    bcsv_row_set_bool  (row, 3, true);

    /* Visit all 4 columns */
    struct VisitResult vr;
    memset(&vr, 0, sizeof(vr));
    bcsv_row_visit_const(row, 0, 4, visit_cb, &vr);

    TEST_ASSERT_EQ_INT((int)vr.count, 4, "visited 4 columns");
    TEST_ASSERT_EQ_INT(vr.int_val, 42, "visit int32 = 42");
    TEST_ASSERT_NEAR(vr.dbl_val, 3.14, 1e-6, "visit double = 3.14");
    TEST_ASSERT_EQ_STR(vr.str_val, "hello", "visit string = hello");
    TEST_ASSERT(vr.bool_val == true, "visit bool = true");

    /* Visit type tracking */
    TEST_ASSERT_EQ_INT(vr.types[0], BCSV_TYPE_INT32, "col 0 type INT32");
    TEST_ASSERT_EQ_INT(vr.types[1], BCSV_TYPE_DOUBLE, "col 1 type DOUBLE");
    TEST_ASSERT_EQ_INT(vr.types[2], BCSV_TYPE_STRING, "col 2 type STRING");
    TEST_ASSERT_EQ_INT(vr.types[3], BCSV_TYPE_BOOL, "col 3 type BOOL");

    /* Visit partial range (columns 1-2 only) */
    memset(&vr, 0, sizeof(vr));
    bcsv_row_visit_const(row, 1, 2, visit_cb, &vr);
    TEST_ASSERT_EQ_INT((int)vr.count, 2, "visited 2 columns (partial range)");
    TEST_ASSERT_NEAR(vr.dbl_val, 3.14, 1e-6, "partial visit double = 3.14");
    TEST_ASSERT_EQ_STR(vr.str_val, "hello", "partial visit string = hello");

    /* Visit with out-of-bounds should set error */
    bcsv_clear_last_error();
    bcsv_row_visit_const(row, 0, 10, visit_cb, &vr);
    const char* err = bcsv_last_error();
    TEST_ASSERT(strlen(err) > 0, "visit out-of-bounds sets error");

    /* Visit with NULL callback should not crash */
    bcsv_row_visit_const(row, 0, 4, NULL, NULL);
    TEST_ASSERT(true, "visit with NULL callback doesn't crash");

    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

/* ── Sampler API ───────────────────────────────────────────────────── */
static void test_sampler_basic(void) {
    TEST_START("Sampler Basic: conditional filter");

    /* Create a BCSV file with 100 rows, id=0..99, value=i*1.5 */
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",    BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "value", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "name",  BCSV_TYPE_STRING);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_sampler_basic.bcsv");

    bcsv_writer_t writer = bcsv_writer_create(layout);
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    bcsv_row_t row = bcsv_writer_row(writer);
    for (int i = 0; i < 100; ++i) {
        bcsv_row_set_int32(row, 0, i);
        bcsv_row_set_double(row, 1, i * 1.5);
        char name[32]; snprintf(name, sizeof(name), "row_%d", i);
        bcsv_row_set_string(row, 2, name);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);

    /* Open reader and create sampler */
    bcsv_reader_t reader = bcsv_reader_create();
    bool ok = bcsv_reader_open(reader, filepath);
    TEST_ASSERT(ok, "reader opened for sampler");

    bcsv_sampler_t sampler = bcsv_sampler_create(reader);
    TEST_ASSERT(sampler != NULL, "sampler created");

    /* Set conditional: only rows where id >= 50 */
    ok = bcsv_sampler_set_conditional(sampler, "X[0][0] >= 50");
    TEST_ASSERT(ok, "sampler_set_conditional compiled OK");

    /* Verify getConditional */
    const char* cond = bcsv_sampler_get_conditional(sampler);
    TEST_ASSERT_EQ_STR(cond, "X[0][0] >= 50", "get_conditional returns expression");

    /* Mode defaults */
    TEST_ASSERT_EQ_INT(bcsv_sampler_get_mode(sampler), BCSV_SAMPLER_TRUNCATE, "default mode = TRUNCATE");

    /* Set and verify mode */
    bcsv_sampler_set_mode(sampler, BCSV_SAMPLER_EXPAND);
    TEST_ASSERT_EQ_INT(bcsv_sampler_get_mode(sampler), BCSV_SAMPLER_EXPAND, "mode set to EXPAND");
    bcsv_sampler_set_mode(sampler, BCSV_SAMPLER_TRUNCATE);

    /* Iterate and count matching rows */
    int count = 0;
    while (bcsv_sampler_next(sampler)) {
        const_bcsv_row_t srow = bcsv_sampler_row(sampler);
        int32_t id = bcsv_row_get_int32(srow, 0);
        TEST_ASSERT(id >= 50, "sampler row id >= 50");
        if (count == 0) {
            TEST_ASSERT_EQ_INT(id, 50, "first sampler result id=50");
        }
        count++;
    }
    TEST_ASSERT_EQ_INT(count, 50, "sampler filtered to 50 rows");

    /* output_layout with no selection is empty (row comes from reader directly) */
    const_bcsv_layout_t out_layout = bcsv_sampler_output_layout(sampler);
    TEST_ASSERT(out_layout != NULL, "sampler output_layout non-NULL");
    TEST_ASSERT_EQ_INT((int)bcsv_layout_column_count(out_layout), 0, "output_layout has 0 columns (no selection = empty layout)");

    /* error_msg should be empty on success */
    const char* serr = bcsv_sampler_error_msg(sampler);
    TEST_ASSERT(serr != NULL && strlen(serr) == 0, "sampler error_msg empty on success");

    bcsv_sampler_destroy(sampler);
    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_layout_destroy(layout);
}

static void test_sampler_selection(void) {
    TEST_START("Sampler: selection (projection)");

    /* Create file with 5 columns: id, x, y, z, name */
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",   BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "x",    BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "y",    BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 3, "z",    BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 4, "name", BCSV_TYPE_STRING);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_sampler_select.bcsv");

    bcsv_writer_t writer = bcsv_writer_create(layout);
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    bcsv_row_t row = bcsv_writer_row(writer);
    for (int i = 0; i < 20; ++i) {
        bcsv_row_set_int32 (row, 0, i);
        bcsv_row_set_double(row, 1, i * 0.1);
        bcsv_row_set_double(row, 2, i * 0.2);
        bcsv_row_set_double(row, 3, i * 0.3);
        char name[32]; snprintf(name, sizeof(name), "item_%d", i);
        bcsv_row_set_string(row, 4, name);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);

    /* Open and create sampler with selection (project to id, y only) */
    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);

    bcsv_sampler_t sampler = bcsv_sampler_create(reader);
    bool ok = bcsv_sampler_set_selection(sampler, "X[0][0], X[0][2]");
    TEST_ASSERT(ok, "sampler selection compiled");

    /* Verify getSelection */
    const char* sel = bcsv_sampler_get_selection(sampler);
    TEST_ASSERT(strlen(sel) > 0, "get_selection returns non-empty expression");

    /* Output layout should have 2 columns */
    const_bcsv_layout_t out = bcsv_sampler_output_layout(sampler);
    TEST_ASSERT_EQ_INT((int)bcsv_layout_column_count(out), 2, "output_layout has 2 columns");

    /* Iterate and verify projection */
    int count = 0;
    while (bcsv_sampler_next(sampler)) {
        const_bcsv_row_t srow = bcsv_sampler_row(sampler);
        int32_t id = bcsv_row_get_int32(srow, 0);
        double y_val = bcsv_row_get_double(srow, 1);
        TEST_ASSERT_EQ_INT(id, count, "projected id matches");
        TEST_ASSERT_NEAR(y_val, count * 0.2, 1e-9, "projected y matches");

        /* Check sourceRowPos (1-based: rowPos is incremented after read) */
        size_t src_pos = bcsv_sampler_source_row_pos(sampler);
        TEST_ASSERT_EQ_INT((int)src_pos, count + 1, "source_row_pos matches (1-based)");

        count++;
    }
    TEST_ASSERT_EQ_INT(count, 20, "all 20 rows projected");

    bcsv_sampler_destroy(sampler);
    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_layout_destroy(layout);
}

static void test_sampler_combined(void) {
    TEST_START("Sampler: conditional + selection combined");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",    BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "value", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "name",  BCSV_TYPE_STRING);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_sampler_combined.bcsv");

    bcsv_writer_t writer = bcsv_writer_create_zoh(layout);
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    bcsv_row_t row = bcsv_writer_row(writer);
    for (int i = 0; i < 100; ++i) {
        bcsv_row_set_int32(row, 0, i);
        bcsv_row_set_double(row, 1, i * 2.0);
        char name[32]; snprintf(name, sizeof(name), "item_%d", i);
        bcsv_row_set_string(row, 2, name);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);

    bcsv_sampler_t sampler = bcsv_sampler_create(reader);

    /* Filter: value < 20 (i.e. id < 10) */
    bool ok = bcsv_sampler_set_conditional(sampler, "value < 20 && starts_with(name, 'item_')");
    TEST_ASSERT(ok, "conditional compiled");

    /* Project: only id and name */
    ok = bcsv_sampler_set_selection(sampler, "id, name");
    TEST_ASSERT(ok, "selection compiled");

    int count = 0;
    while (bcsv_sampler_next(sampler)) {
        const_bcsv_row_t srow = bcsv_sampler_row(sampler);
        int32_t id = bcsv_row_get_int32(srow, 0);
        TEST_ASSERT(id < 10, "combined: id < 10");
        count++;
    }
    TEST_ASSERT_EQ_INT(count, 10, "combined filter+select yields 10 rows");

    bcsv_sampler_destroy(sampler);
    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_layout_destroy(layout);
}

static void test_sampler_compile_error(void) {
    TEST_START("Sampler: compile error handling");

    /* Create a minimal file */
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id", BCSV_TYPE_INT32);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_sampler_err.bcsv");

    bcsv_writer_t writer = bcsv_writer_create(layout);
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    bcsv_row_set_int32(bcsv_writer_row(writer), 0, 1);
    bcsv_writer_next(writer);
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);

    bcsv_sampler_t sampler = bcsv_sampler_create(reader);

    /* Invalid expression should fail */
    bool ok = bcsv_sampler_set_conditional(sampler, "X[0][999] >= 50");
    TEST_ASSERT(!ok, "invalid conditional fails");

    const char* err = bcsv_sampler_error_msg(sampler);
    TEST_ASSERT(err != NULL && strlen(err) > 0, "sampler error msg non-empty on failure");

    bcsv_sampler_destroy(sampler);
    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_layout_destroy(layout);
}

/* ── Visit on reader rows (integration) ────────────────────────────── */
static void test_visit_on_reader_rows(void) {
    TEST_START("Visit on Reader Rows (integration)");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id",   BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "val",  BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "name", BCSV_TYPE_STRING);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_visit_reader.bcsv");

    bcsv_writer_t writer = bcsv_writer_create_zoh(layout);
    bcsv_writer_open(writer, filepath, true, 1, 64, BCSV_FLAG_NONE);
    bcsv_row_t row = bcsv_writer_row(writer);
    bcsv_row_set_int32(row, 0, 7);
    bcsv_row_set_double(row, 1, 99.5);
    bcsv_row_set_string(row, 2, "test");
    bcsv_writer_next(writer);
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);
    TEST_ASSERT(bcsv_reader_next(reader), "reader next");

    const_bcsv_row_t rrow = bcsv_reader_row(reader);

    struct VisitResult vr;
    memset(&vr, 0, sizeof(vr));
    bcsv_row_visit_const(rrow, 0, 3, visit_cb, &vr);

    TEST_ASSERT_EQ_INT((int)vr.count, 3, "visited 3 reader columns");
    TEST_ASSERT_EQ_INT(vr.int_val, 7, "visit reader int32 = 7");
    TEST_ASSERT_NEAR(vr.dbl_val, 99.5, 1e-6, "visit reader double = 99.5");
    TEST_ASSERT_EQ_STR(vr.str_val, "test", "visit reader string = test");

    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_layout_destroy(layout);
}

/* ── Cross-format: BCSV → CSV → BCSV ──────────────────────────────── */
static void test_cross_format(void) {
    TEST_START("Cross-Format BCSV → CSV → BCSV");

    int num_rows = 20;
    bcsv_layout_t layout = create_test_layout();

    /* Step 1: Write BCSV */
    char bcsv_path[256], csv_path[256], bcsv2_path[256];
    make_path(bcsv_path, sizeof(bcsv_path), "cross_original.bcsv");
    make_path(csv_path, sizeof(csv_path), "cross_intermediate.csv");
    make_path(bcsv2_path, sizeof(bcsv2_path), "cross_converted.bcsv");

    bcsv_writer_t bw = bcsv_writer_create_zoh(layout);
    bcsv_writer_open(bw, bcsv_path, true, 1, 64, BCSV_FLAG_NONE);
    for (int i = 0; i < num_rows; ++i) {
        fill_test_row(bcsv_writer_row(bw), i);
        bcsv_writer_next(bw);
    }
    bcsv_writer_close(bw);

    /* Step 2: Read BCSV → Write CSV */
    bcsv_reader_t br = bcsv_reader_create();
    bcsv_reader_open(br, bcsv_path);

    bcsv_csv_writer_t cw = bcsv_csv_writer_create(layout, ',', '.');
    bcsv_csv_writer_open(cw, csv_path, true, true);
    while (bcsv_reader_next(br)) {
        bcsv_csv_writer_write(cw, bcsv_reader_row(br));
    }
    bcsv_csv_writer_close(cw);
    bcsv_reader_close(br);

    /* Step 3: Read CSV → Write BCSV (Delta) */
    bcsv_csv_reader_t cr = bcsv_csv_reader_create(layout, ',', '.');
    bcsv_csv_reader_open(cr, csv_path, true);

    bcsv_writer_t bw2 = bcsv_writer_create_delta(layout);
    bcsv_writer_open(bw2, bcsv2_path, true, 1, 64, BCSV_FLAG_NONE);
    while (bcsv_csv_reader_next(cr)) {
        bcsv_writer_write(bw2, bcsv_csv_reader_row(cr));
    }
    bcsv_writer_close(bw2);
    bcsv_csv_reader_close(cr);

    /* Step 4: Read converted BCSV and verify */
    bcsv_reader_t br2 = bcsv_reader_create();
    bcsv_reader_open(br2, bcsv2_path);
    int count = 0;
    while (bcsv_reader_next(br2)) {
        verify_test_row(bcsv_reader_row(br2), count);
        count++;
    }
    TEST_ASSERT_EQ_INT(count, num_rows, "cross-format: all rows preserved");
    bcsv_reader_close(br2);

    bcsv_reader_destroy(br);
    bcsv_reader_destroy(br2);
    bcsv_csv_reader_destroy(cr);
    bcsv_csv_writer_destroy(cw);
    bcsv_writer_destroy(bw);
    bcsv_writer_destroy(bw2);
    bcsv_layout_destroy(layout);
}

/* ── Multi-packet file (10K rows) ──────────────────────────────────── */
/* ------------------------------------------------------------------------
 * Row-codec selection, and the flags the header ends up carrying.
 *
 * Two defects met here, both silent, both fixed in 1.5.17:
 *
 *   1. bcsv_writer_create is documented as the flat writer and tagged its
 *      handle Type::Flat, but constructed bcsv::Writer<Layout> — which takes
 *      the DEFAULT template argument, RowCodecDelta002. So every caller asking
 *      for flat got delta, including both C# bindings, which routed "flat" there.
 *      Nothing reported it: the file was valid, its header honestly said delta,
 *      and only comparing the header against the request would have shown it.
 *
 *   2. There was no way to ask a writer what it had written. The row-codec
 *      flags are set from the codec rather than from bcsv_writer_open's flags
 *      argument, so the only way to check was to close the file and reopen it.
 *      bcsv_writer_file_flags answers it directly.
 *
 * The assertion that matters is that each constructor gives the codec it names,
 * and that each writer agrees with the reader about which.
 * ---------------------------------------------------------------------- */
static void test_row_codec_selection_and_flags(void) {
    TEST_START("Row Codec Selection and File Flags");

    /* ZERO_ORDER_HOLD=1, BATCH_COMPRESS=8, DELTA_ENCODING=16, DELTA_SPARSE=64 */
    const char* names[4] = { "flat", "zoh", "delta", "delta_sparse" };
    const int expect[4] = { 8, 1 | 8, 8 | 16, 8 | 64 };

    /* 0 to 3: by name, 4 to 6: the constructors of the first three codecs */
    for (int i = 0; i < 7; i++) {
        char path[256];
        char name[64];
        snprintf(name, sizeof(name), "test_codec_flags_%d.bcsv", i);
        make_path(path, sizeof(path), name);

        bcsv_layout_t layout = bcsv_layout_create();
        bcsv_layout_add_column(layout, 0, "v", BCSV_TYPE_INT32);

        bcsv_writer_t writer = (i < 4)  ? bcsv_writer_create_ex(layout, names[i])
                             : (i == 4) ? bcsv_writer_create(layout)
                             : (i == 5) ? bcsv_writer_create_zoh(layout)
                                        : bcsv_writer_create_delta(layout);
        TEST_ASSERT(writer != NULL, "writer created");

        /* Ask for BATCH_COMPRESS only. The row-codec bits are not ours to set;
         * whatever we passed for them would be replaced anyway. */
        TEST_ASSERT(bcsv_writer_open(writer, path, true, 6, 64, 8), "writer opened");

        bcsv_row_t row = bcsv_writer_row(writer);
        for (int r = 0; r < 64; r++) {
            bcsv_row_set_int32(row, 0, r);
            bcsv_writer_next(writer);
        }

        int reported = bcsv_writer_file_flags(writer);
        bcsv_writer_close(writer);

        TEST_ASSERT_EQ_INT(reported, expect[i % 4],
                           "writer reports the codec it was constructed with");

        bcsv_reader_t reader = bcsv_reader_create();
        TEST_ASSERT(bcsv_reader_open(reader, path), "reader opened");
        TEST_ASSERT_EQ_INT(bcsv_reader_file_flags(reader), reported,
                           "reader and writer agree on the header flags");
        int rows = 0;
        while (bcsv_reader_next(reader) && bcsv_row_get_int32(bcsv_reader_row(reader), 0) == rows) rows++;
        TEST_ASSERT_EQ_INT(rows, 64, "all rows read back");
        bcsv_reader_close(reader);
        bcsv_reader_destroy(reader);

        bcsv_writer_destroy(writer);
        bcsv_layout_destroy(layout);
        remove(path);
        printf("  %-12s -> flags %d\n", names[i % 4], reported);
    }

    bcsv_layout_t layout = bcsv_layout_create();
    const char* unknown[4] = { "Delta", "delta_spars", "", NULL };
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT(bcsv_writer_create_ex(layout, unknown[i]) == NULL, "an unknown name is refused");
        TEST_ASSERT(strstr(bcsv_last_error(), i < 3 ? "Unknown row codec" : "row_codec") != NULL, "the error says why");
    }
    bcsv_layout_destroy(layout);
}

#ifdef BCSV_HAS_ZSTD
static void test_zstd(void) {
    TEST_START("zstd packets");

    const int zstd = BCSV_FLAG_BATCH_COMPRESS | BCSV_FLAG_ZSTD_COMPRESS;
    char path[256];
    make_path(path, sizeof(path), "test_zstd.bcsv");
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "v", BCSV_TYPE_INT32);
    bcsv_writer_t writer = bcsv_writer_create_delta(layout);

    TEST_ASSERT(!bcsv_writer_open(writer, path, true, 0, 64, zstd), "refused without compression");
    TEST_ASSERT(strstr(bcsv_last_error(), "ZSTD_COMPRESS") != NULL, "the error names the flag");
    TEST_ASSERT(bcsv_writer_open(writer, path, true, 3, 64, zstd), "writer opened");
    for (int r = 0; r < 1000; r++) {
        bcsv_row_set_int32(bcsv_writer_row(writer), 0, r * 7);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, path), "reader opened");
    TEST_ASSERT_EQ_INT(bcsv_reader_file_flags(reader), zstd | BCSV_FLAG_DELTA_ENCODING, "the file has the flag");
    int rows = 0;
    while (bcsv_reader_next(reader) && bcsv_row_get_int32(bcsv_reader_row(reader), 0) == rows * 7) rows++;
    TEST_ASSERT_EQ_INT(rows, 1000, "all rows read back");
    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
    remove(path);
}
#endif

static void test_multi_packet(void) {
    TEST_START("Multi-Packet File (10K rows)");

    int num_rows = 10000;
    bcsv_layout_t layout = create_test_layout();
    bcsv_writer_t writer = bcsv_writer_create_zoh(layout);

    char filepath[256];
    make_path(filepath, sizeof(filepath), "test_10k.bcsv");

    /* Small block size to force multiple packets */
    bcsv_writer_open(writer, filepath, true, 1, 4, BCSV_FLAG_NONE);
    bcsv_row_t row = bcsv_writer_row(writer);
    for (int i = 0; i < num_rows; ++i) {
        fill_test_row(row, i);
        bcsv_writer_next(writer);
    }
    bcsv_writer_close(writer);

    /* Read and verify */
    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_reader_open(reader, filepath);

    size_t rc = bcsv_reader_count_rows(reader);
    TEST_ASSERT_EQ_INT((int)rc, num_rows, "10K count_rows");

    int count = 0;
    while (bcsv_reader_next(reader)) {
        if (count == 0 || count == 5000 || count == 9999) {
            verify_test_row(bcsv_reader_row(reader), count);
        }
        count++;
    }
    TEST_ASSERT_EQ_INT(count, num_rows, "read all 10K rows");

    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* ── File flags ────────────────────────────────────────────────────── */
static void test_file_flags(void) {
    TEST_START("File Flags Constants");

    TEST_ASSERT_EQ_INT(BCSV_FLAG_NONE,           0,    "FLAG_NONE = 0");
    TEST_ASSERT_EQ_INT(BCSV_FLAG_ZOH,            1,    "FLAG_ZOH = 1");
    TEST_ASSERT_EQ_INT(BCSV_FLAG_NO_FILE_INDEX,  2,    "FLAG_NO_FILE_INDEX = 2");
    TEST_ASSERT_EQ_INT(BCSV_FLAG_STREAM_MODE,    4,    "FLAG_STREAM_MODE = 4");
    TEST_ASSERT_EQ_INT(BCSV_FLAG_BATCH_COMPRESS, 8,    "FLAG_BATCH_COMPRESS = 8");
    TEST_ASSERT_EQ_INT(BCSV_FLAG_DELTA_ENCODING, 16,   "FLAG_DELTA_ENCODING = 16");

    /* bitwise combination */
    bcsv_file_flags_t combined = (bcsv_file_flags_t)(BCSV_FLAG_ZOH | BCSV_FLAG_BATCH_COMPRESS);
    TEST_ASSERT_EQ_INT(combined, 9, "ZOH|BATCH_COMPRESS = 9");
}

/* ── Error-channel regression tests ────────────────────────────────── */
static void test_error_channel_regressions(void) {
    TEST_START("Error Channel Regressions (non-empty errors + success clears)");

    char bcsv_path[256], csv_path[256], missing[256];
    make_path(bcsv_path, sizeof(bcsv_path), "err_channel.bcsv");
    make_path(csv_path, sizeof(csv_path), "err_channel.csv");
    make_path(missing, sizeof(missing), "err_channel_missing_xyz.bcsv");
    remove(missing);

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id", BCSV_TYPE_INT32);

    bcsv_writer_t w = bcsv_writer_create(layout);
    TEST_ASSERT(bcsv_writer_open(w, bcsv_path, true, 1, 64, BCSV_FLAG_NONE),
                "setup: writer opened");
    bcsv_row_set_int32(bcsv_writer_row(w), 0, 7);
    bcsv_writer_next(w);
    bcsv_writer_close(w);
    bcsv_writer_destroy(w);

    /* reader_open / reader_open_ex / reader_read */
    bcsv_reader_t r = bcsv_reader_create();
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_reader_open(r, missing), "reader_open(missing) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "failed reader_open sets non-empty bcsv_last_error");
    TEST_ASSERT(bcsv_reader_open(r, bcsv_path), "reader_open(valid) succeeds");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "successful reader_open clears stale error");
    TEST_ASSERT(!bcsv_reader_read(r, 99), "reader_read(out-of-range) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "failed reader_read sets non-empty bcsv_last_error");
    TEST_ASSERT(bcsv_reader_read(r, 0), "reader_read(valid) succeeds");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "successful reader_read clears stale error");
    bcsv_reader_close(r);
    TEST_ASSERT(!bcsv_reader_open_ex(r, missing, false), "reader_open_ex(missing) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "failed reader_open_ex sets non-empty bcsv_last_error");
    TEST_ASSERT(bcsv_reader_open_ex(r, bcsv_path, false), "reader_open_ex(valid) succeeds");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "successful reader_open_ex clears stale error");
    bcsv_reader_close(r);
    bcsv_reader_destroy(r);

    /* csv_writer_open: fail on existing file without overwrite, then success */
    bcsv_csv_writer_t cw = bcsv_csv_writer_create(layout, ',', '.');
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_csv_writer_open(cw, bcsv_path, false, true),
                "csv_writer_open(existing, overwrite=false) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "failed csv_writer_open sets non-empty bcsv_last_error");
    TEST_ASSERT(bcsv_csv_writer_open(cw, csv_path, true, true),
                "csv_writer_open(valid) succeeds");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "successful csv_writer_open clears stale error");
    bcsv_row_set_int32(bcsv_csv_writer_row(cw), 0, 42);
    bcsv_csv_writer_next(cw);
    bcsv_csv_writer_close(cw);
    bcsv_csv_writer_destroy(cw);

    /* csv_reader_open / csv_reader_next */
    bcsv_csv_reader_t cr = bcsv_csv_reader_create(layout, ',', '.');
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_csv_reader_open(cr, missing, true),
                "csv_reader_open(missing) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "failed csv_reader_open sets non-empty bcsv_last_error");
    TEST_ASSERT(bcsv_csv_reader_open(cr, csv_path, true),
                "csv_reader_open(valid) succeeds");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "successful csv_reader_open clears stale error");
    /* Force a stale error, then let a successful read clear it. */
    TEST_ASSERT(!bcsv_csv_reader_open(cr, csv_path, true),
                "csv_reader_open while open fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "re-open failure sets error");
    TEST_ASSERT(bcsv_csv_reader_next(cr), "csv_reader_next reads row");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "successful csv_reader_next clears stale error");
    bcsv_csv_reader_close(cr);
    bcsv_csv_reader_destroy(cr);

    remove(bcsv_path);
    remove(csv_path);
    bcsv_layout_destroy(layout);
}

/* ── Extended NULL-pointer safety ──────────────────────────────────── */
static void test_null_safety_extended(void) {
    TEST_START("Extended NULL Safety (row, layout, files, columnar bufs)");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "i", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "s", BCSV_TYPE_STRING);
    bcsv_row_t row = bcsv_row_create(layout);

    /* Scalar row getters/setters/try_get on NULL row */
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_row_get_int32(NULL, 0) == 0, "row_get_int32(NULL) returns 0");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "row_get_int32(NULL) sets error");
    bcsv_clear_last_error();
    bcsv_row_set_int32(NULL, 0, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "row_set_int32(NULL) sets error");
    bcsv_clear_last_error();
    int32_t out = 123;
    TEST_ASSERT(!bcsv_row_try_get_int32(NULL, 0, &out) && out == 123,
                "try_get_int32(NULL row) returns false, *out untouched");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "try_get_int32(NULL row) sets error");
    TEST_ASSERT(!bcsv_row_try_get_int32(row, 0, NULL),
                "try_get_int32(NULL out) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "try_get_int32(NULL out) sets error");
    bcsv_clear_last_error();
    bcsv_row_set_string(row, 1, NULL);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "row_set_string(NULL value) sets error");

    /* Vector row getters/setters on NULL row */
    int32_t buf[2] = { 1, 2 };
    bcsv_clear_last_error();
    bcsv_row_get_int32_array(NULL, 0, buf, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "row_get_int32_array(NULL row) sets error");
    bcsv_clear_last_error();
    bcsv_row_set_int32_array(NULL, 0, buf, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "row_set_int32_array(NULL row) sets error");

    /* Layout name pointers and bad indices */
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_layout_has_column(layout, NULL),
                "layout_has_column(NULL name) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "layout_has_column(NULL name) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_layout_column_index(layout, NULL) == SIZE_MAX,
                "layout_column_index(NULL name) returns SIZE_MAX");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "layout_column_index(NULL name) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_layout_add_column(layout, 2, NULL, BCSV_TYPE_INT32),
                "layout_add_column(NULL name) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "layout_add_column(NULL name) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_layout_set_column_name(layout, 0, NULL),
                "layout_set_column_name(NULL name) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "layout_set_column_name(NULL name) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_layout_column_name(layout, 99) == NULL,
                "layout_column_name(bad index) returns NULL");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "layout_column_name(bad index) sets error");

    /* File open NULL filename pointers */
    bcsv_reader_t reader = bcsv_reader_create();
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_reader_open(reader, NULL), "reader_open(NULL filename) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "reader_open(NULL filename) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_reader_open_ex(reader, NULL, false),
                "reader_open_ex(NULL filename) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "reader_open_ex(NULL filename) sets error");

    bcsv_writer_t writer = bcsv_writer_create(layout);
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_writer_open(writer, NULL, true, 1, 64, BCSV_FLAG_NONE),
                "writer_open(NULL filename) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "writer_open(NULL filename) sets error");

    bcsv_csv_reader_t csv_reader = bcsv_csv_reader_create(layout, ',', '.');
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_csv_reader_open(csv_reader, NULL, true),
                "csv_reader_open(NULL filename) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "csv_reader_open(NULL filename) sets error");

    bcsv_csv_writer_t csv_writer = bcsv_csv_writer_create(layout, ',', '.');
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_csv_writer_open(csv_writer, NULL, true, true),
                "csv_writer_open(NULL filename) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "csv_writer_open(NULL filename) sets error");

    /* Columnar bufs NULL and per-column NULL */
    char path[256];
    make_path(path, sizeof(path), "null_safety_cols.bcsv");
    TEST_ASSERT(bcsv_writer_open(writer, path, true, 1, 64, BCSV_FLAG_NONE),
                "setup: writer open for columnar NULL tests");
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_writer_write_columns(writer, NULL, 2, 1),
                "write_columns(NULL bufs) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "write_columns(NULL bufs) sets error");
    const void* wbufs[2] = { NULL, NULL };
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_writer_write_columns(writer, wbufs, 2, 1),
                "write_columns(NULL column buffer) returns false");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "write_columns(NULL column buffer) sets error");
    bcsv_writer_close(writer);

    TEST_ASSERT(bcsv_reader_open(reader, path), "setup: reader open for columnar NULL tests");
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_reader_read_columns(reader, NULL, 2, 1) == 0,
                "read_columns(NULL bufs) returns 0");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "read_columns(NULL bufs) sets error");
    void* rbufs[2] = { NULL, NULL };
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_reader_read_columns(reader, rbufs, 2, 1) == 0,
                "read_columns(NULL column buffer) returns 0");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "read_columns(NULL column buffer) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(strcmp(bcsv_reader_column_string(NULL, 0, 0), "") == 0,
                "reader_column_string(NULL) returns empty");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "reader_column_string(NULL) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_reader_column_string_count(NULL, 0) == 0,
                "reader_column_string_count(NULL) returns 0");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "reader_column_string_count(NULL) sets error");
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_reader_column_strings_packed(NULL, 0, NULL, 0) == 0,
                "reader_column_strings_packed(NULL) returns 0");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "reader_column_strings_packed(NULL) sets error");

    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);
    bcsv_writer_destroy(writer);
    bcsv_csv_reader_destroy(csv_reader);
    bcsv_csv_writer_destroy(csv_writer);
    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
    remove(path);
}

/* ── Setter/array safety independent of core RANGE_CHECKING ────────── */
static void test_row_set_and_array_safety(void) {
    TEST_START("Row Setter/Array Safety (type, negative index, overflow)");

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "i", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "d", BCSV_TYPE_DOUBLE);
    bcsv_layout_add_column(layout, 2, "i2", BCSV_TYPE_INT32);
    bcsv_row_t row = bcsv_row_create(layout);

    /* Type-mismatched scalar setter must fail loudly and leave data intact */
    bcsv_row_set_int32(row, 0, 5);
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "valid set_int32 clears error");
    bcsv_row_set_double(row, 0, 2.5);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "type-mismatched set_double sets error");
    TEST_ASSERT(bcsv_row_get_int32(row, 0) == 5,
                "type-mismatched setter leaves original value intact");
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "valid get_int32 clears error");
    bcsv_row_set_int32(row, 99, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "out-of-range set_int32 sets error");
    bcsv_row_set_int32(row, -1, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "negative-column set_int32 sets error");
    bcsv_row_set_int32(row, 0, 9);
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "valid set_int32 after failures clears error");

    /* Array type mismatch, negative start, overflow count, NULL buffer */
    int32_t ivals[2] = { 11, 22 };
    double  dvals[2] = { -1.0, -1.0 };
    bcsv_row_set_int32_array(row, 0, ivals, 1);
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "valid set_int32_array succeeds");
    TEST_ASSERT(bcsv_row_get_int32(row, 0) == 11, "set_int32_array wrote value");

    bcsv_row_get_double_array(row, 0, dvals, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "type-mismatched get_double_array sets error");
    TEST_ASSERT(dvals[0] == -1.0, "failed get array leaves destination untouched");
    bcsv_row_set_double_array(row, 0, dvals, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "type-mismatched set_double_array sets error");
    TEST_ASSERT(bcsv_row_get_int32(row, 0) == 11,
                "failed set array leaves row value untouched");

    double one_d = -7.0;
    bcsv_clear_last_error();
    bcsv_row_get_int32_array(row, -1, ivals, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "negative start_col get_array sets error");
    bcsv_clear_last_error();
    bcsv_row_set_int32_array(row, -1, ivals, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "negative start_col set_array sets error");

    int32_t one_i = 77;
    bcsv_clear_last_error();
    bcsv_row_get_int32_array(row, 0, &one_i, (size_t)-1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "overflow count get_array sets error");
    TEST_ASSERT(one_i == 77, "overflow count get_array writes nothing");
    bcsv_clear_last_error();
    bcsv_row_set_int32_array(row, 0, &one_i, (size_t)-1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0,
                "overflow count set_array sets error");
    TEST_ASSERT(bcsv_row_get_int32(row, 0) == 11,
                "overflow count set_array writes nothing");
    (void)one_d;

    bcsv_clear_last_error();
    bcsv_row_get_int32_array(row, 0, NULL, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "get_array(NULL buffer, count=1) sets error");
    bcsv_clear_last_error();
    bcsv_row_set_int32_array(row, 0, NULL, 1);
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "set_array(NULL buffer, count=1) sets error");

    /* count == 0 at end is a valid no-op, even with a NULL buffer */
    bcsv_clear_last_error();
    bcsv_row_get_int32_array(row, 3, NULL, 0);
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "get_array(count=0) is a clean no-op");
    bcsv_clear_last_error();
    bcsv_row_set_int32_array(row, 3, NULL, 0);
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "set_array(count=0) is a clean no-op");

    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

/* ── Writer open validation, reader_layout contract, layout assign ── */
static void test_void_column(void) {
    TEST_START("VOID Column");

    bcsv_layout_t layout = bcsv_layout_create();
    TEST_ASSERT(bcsv_layout_add_column(layout, 0, "v", (bcsv_type_t)255), "add a VOID column");
    bcsv_row_t row = bcsv_row_create(layout);
    TEST_ASSERT(bcsv_row_get_double(row, 0) == 0.0, "get_double of VOID");
    TEST_ASSERT(strstr(bcsv_last_error(), "bcsv_row_get_double") && strstr(bcsv_last_error(), "VOID"),
                "get_double names VOID and itself");
    bcsv_row_destroy(row);
    bcsv_layout_destroy(layout);
}

static void test_contracts_regressions(void) {
    TEST_START("Contracts: writer_open ranges, reader_layout, self-assign, NULL layout");

    char path[256];
    make_path(path, sizeof(path), "contracts_regressions.bcsv");
    remove(path);

    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "id", BCSV_TYPE_INT32);
    bcsv_writer_t writer = bcsv_writer_create(layout);

    /* Existing callers pass (0, 0): out-of-range values are clamped, and the
     * file is complete and readable. */
    static const struct { int compress, block_kb; } opens[] = {
        {0, 0}, {-1, 64}, {10, 64}, {12, 64}, {1, 0}, {1, -4}, {9, 64}, {1, 64},
    };
    bcsv_row_t ext = bcsv_row_create(layout);
    for (size_t i = 0; i < sizeof(opens) / sizeof(opens[0]); ++i) {
        bcsv_clear_last_error();
        TEST_ASSERT(bcsv_writer_open(writer, path, true, opens[i].compress, opens[i].block_kb, BCSV_FLAG_NONE),
                    "writer_open clamps out-of-range compression / block size");
        TEST_ASSERT(bcsv_last_error()[0] == '\0', "clamped writer_open leaves no error");
        bcsv_row_set_int32(ext, 0, 1234);
        TEST_ASSERT(bcsv_writer_write(writer, ext), "write after clamped open");
        bcsv_writer_close(writer);
        bcsv_reader_t check = bcsv_reader_create();
        TEST_ASSERT(bcsv_reader_open(check, path), "file from clamped open is readable");
        TEST_ASSERT(bcsv_reader_next(check) &&
                    bcsv_row_get_int32(bcsv_reader_row(check), 0) == 1234, "its row reads back");
        bcsv_reader_destroy(check);
    }
    TEST_ASSERT(bcsv_writer_open(writer, path, true, 1, 64, BCSV_FLAG_NONE), "writer_open(valid)");

    /* writer_write success clears stale error */
    bcsv_row_set_int32(ext, 0, 5);
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_writer_write(writer, NULL), "writer_write(NULL row) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "writer_write(NULL row) sets error");
    TEST_ASSERT(bcsv_writer_write(writer, ext), "writer_write(valid row) succeeds");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "writer_write success clears stale error");
    bcsv_writer_close(writer);
    bcsv_writer_destroy(writer);
    bcsv_row_destroy(ext);

    /* reader_layout: NULL before open and after close, non-NULL while open */
    bcsv_reader_t reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_layout(reader) == NULL,
                "reader_layout is NULL before open");
    TEST_ASSERT(bcsv_reader_open(reader, path), "reader_open(contracts file) succeeds");
    const_bcsv_layout_t rl = bcsv_reader_layout(reader);
    TEST_ASSERT(rl != NULL && bcsv_layout_column_count(rl) == 1,
                "reader_layout is non-NULL while open");
    bcsv_reader_close(reader);
    TEST_ASSERT(bcsv_reader_layout(reader) == NULL,
                "reader_layout is NULL after close");
    bcsv_reader_destroy(reader);

    /* sampler_next success clears stale error */
    reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, path), "setup: reader for sampler");
    bcsv_sampler_t sampler = bcsv_sampler_create(reader);
    TEST_ASSERT(bcsv_sampler_set_conditional(sampler, "true"),
                "sampler conditional compiles");
    bcsv_clear_last_error();
    TEST_ASSERT(!bcsv_sampler_next(NULL), "sampler_next(NULL) fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "sampler_next(NULL) sets error");
    TEST_ASSERT(bcsv_sampler_next(sampler), "sampler_next returns first row");
    TEST_ASSERT(bcsv_last_error()[0] == '\0',
                "sampler_next success clears stale error");
    /* ... and so does the end of the data: it is not an error */
    TEST_ASSERT(!bcsv_sampler_next(NULL), "sampler_next(NULL) fails again");
    TEST_ASSERT(!bcsv_sampler_next(sampler), "sampler_next reaches the end");
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "sampler_next at the end clears stale error");
    TEST_ASSERT(bcsv_sampler_error_msg(sampler)[0] == '\0', "sampler has no message at the end");
    bcsv_sampler_destroy(sampler);
    bcsv_reader_close(reader);
    bcsv_reader_destroy(reader);

    /* reader_next at the end of the file clears an earlier error */
    reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, path), "setup: reader for end-of-file check");
    TEST_ASSERT(!bcsv_reader_read(reader, 99), "read beyond the last row fails");
    TEST_ASSERT(strlen(bcsv_last_error()) > 0, "read beyond the last row sets error");
    while (bcsv_reader_next(reader)) { }
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "reader_next at the end clears stale error");
    TEST_ASSERT(bcsv_reader_error_msg(reader)[0] == '\0', "reader has no message at the end");
    bcsv_reader_destroy(reader);

    /* a file without packet index opens; the index is built when it is needed */
    bcsv_writer_t no_index = bcsv_writer_create(layout);
    TEST_ASSERT(bcsv_writer_open(no_index, path, true, 1, 64, BCSV_FLAG_NO_FILE_INDEX),
                "setup: NO_FILE_INDEX writer");
    bcsv_row_t src = bcsv_row_create(layout);
    for (int i = 0; i < 1000; ++i) {
        bcsv_row_set_int32(src, 0, i);
        bcsv_writer_write(no_index, src);
    }
    bcsv_writer_close(no_index);
    bcsv_writer_destroy(no_index);
    bcsv_row_destroy(src);
    reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, path), "reader_open(NO_FILE_INDEX) succeeds");
    TEST_ASSERT(bcsv_reader_count_rows(reader) == 1000, "NO_FILE_INDEX row count");
    TEST_ASSERT(bcsv_reader_next(reader), "NO_FILE_INDEX sequential read");
    TEST_ASSERT(bcsv_reader_read(reader, 777) &&
                bcsv_row_get_int32(bcsv_reader_row(reader), 0) == 777, "NO_FILE_INDEX indexed read");
    bcsv_reader_destroy(reader);

    /* layout_assign self is a no-op */
    bcsv_layout_t self = bcsv_layout_create();
    bcsv_layout_add_column(self, 0, "a", BCSV_TYPE_INT32);
    bcsv_layout_add_column(self, 1, "b", BCSV_TYPE_STRING);
    bcsv_clear_last_error();
    bcsv_layout_assign(self, self);
    TEST_ASSERT(bcsv_layout_column_count(self) == 2,
                "layout_assign(layout, layout) preserves columns");
    TEST_ASSERT(bcsv_last_error()[0] == '\0', "self-assign completes without error");
    TEST_ASSERT(strcmp(bcsv_layout_column_name(self, 0), "a") == 0 &&
                strcmp(bcsv_layout_column_name(self, 1), "b") == 0,
                "self-assign preserves column names");
    bcsv_layout_destroy(self);

    /* NULL layout creates an empty-schema writer / CSV handles */
    bcsv_writer_t empty_writer = bcsv_writer_create(NULL);
    TEST_ASSERT(empty_writer != NULL, "writer_create(NULL) returns empty-schema writer");
    const_bcsv_layout_t empty_layout = bcsv_writer_layout(empty_writer);
    TEST_ASSERT(empty_layout != NULL && bcsv_layout_column_count(empty_layout) == 0,
                "writer_create(NULL) layout has 0 columns");
    bcsv_writer_destroy(empty_writer);
    bcsv_csv_reader_t empty_cr = bcsv_csv_reader_create(NULL, ',', '.');
    TEST_ASSERT(empty_cr != NULL, "csv_reader_create(NULL) returns handle");
    bcsv_csv_reader_destroy(empty_cr);
    bcsv_csv_writer_t empty_cw = bcsv_csv_writer_create(NULL, ',', '.');
    TEST_ASSERT(empty_cw != NULL, "csv_writer_create(NULL) returns handle");
    bcsv_csv_writer_destroy(empty_cw);

    bcsv_layout_destroy(layout);
    remove(path);
}

/* ── 1.6: metadata, footer, creation time, conversion ──────────────── */
#define KEY(text) (text), (sizeof(text) - 1)
#define FAILS(call, part, msg) do { \
    bcsv_clear_last_error(); \
    TEST_ASSERT(!(call) && strstr(bcsv_last_error(), part) != NULL, msg); \
} while(0)

/* "key=value" of a STRING entry */
static bool has_text(const_bcsv_metadata_t metadata, const char* key, const char* value) {
    size_t len = 0;
    const void* data = bcsv_metadata_get_data(metadata, bcsv_metadata_find(metadata, key, strlen(key)), &len);
    return data && len == strlen(value) && memcmp(data, value, len) == 0;
}

static bool set_text(bcsv_metadata_t metadata, const char* key, const char* value) {
    return bcsv_metadata_set_data(metadata, key, strlen(key), BCSV_META_STRING, value, strlen(value));
}

static unsigned char* load_file(const char* path, size_t* size) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char* bytes = (unsigned char*)malloc(*size + 1);
    if (bytes && fread(bytes, 1, *size, f) != *size) { free(bytes); bytes = NULL; }
    fclose(f);
    return bytes;
}

static void store_file(const char* path, const unsigned char* bytes, size_t size) {
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(bytes, 1, size, f);
    fclose(f);
}

static bool file_exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static void test_metadata_object(void) {
    TEST_START("Metadata object");

    bcsv_metadata_t m = bcsv_metadata_create();
    TEST_ASSERT(m != NULL && bcsv_metadata_count(m) == 0, "a new object is empty");
    TEST_ASSERT(bcsv_metadata_set_uint64(m, KEY("u"), UINT64_MAX) && bcsv_metadata_set_int64(m, KEY("i"), INT64_MIN) &&
                bcsv_metadata_set_double(m, KEY("d"), -0.5) && bcsv_metadata_set_bool(m, KEY("b"), true) &&
                bcsv_metadata_set_null(m, KEY("n")), "scalars are set");
    TEST_ASSERT(bcsv_metadata_set_data(m, KEY("s"), BCSV_META_STRING, "a\0b", 3) &&
                bcsv_metadata_set_data(m, KEY("j"), BCSV_META_JSON, "{\"a\":1}", 7) &&
                bcsv_metadata_set_data(m, KEY("y"), BCSV_META_BYTES, "\xFF\0", 2), "texts and bytes are set");
    TEST_ASSERT_EQ_INT(bcsv_metadata_count(m), 8, "8 entries");

    /* Sorted by key, each with its type */
    const char* const keys = "bdijnsuy";
    const bcsv_meta_type_t types[] = {BCSV_META_BOOL, BCSV_META_DOUBLE, BCSV_META_INT64, BCSV_META_JSON,
                                      BCSV_META_NULL, BCSV_META_STRING, BCSV_META_UINT64, BCSV_META_BYTES};
    for (size_t i = 0; i < 8; ++i) {
        size_t len = 0;
        const char* key = bcsv_metadata_key(m, i, &len);
        TEST_ASSERT(key && len == 1 && key[0] == keys[i] && key[1] == '\0' && bcsv_metadata_find(m, key, 1) == i &&
                    bcsv_metadata_type(m, i) == types[i], "key, index and type");

        /* Getter x type: exactly one getter reads each value, the others touch nothing */
        bool b = false; int64_t s64 = 7; uint64_t u64 = 7; double d = 7;
        size_t data_len = 77;
        TEST_ASSERT(bcsv_metadata_get_bool(m, i, &b) == (types[i] == BCSV_META_BOOL) && b == (types[i] == BCSV_META_BOOL), "get_bool");
        TEST_ASSERT(bcsv_metadata_get_int64(m, i, &s64) == (types[i] == BCSV_META_INT64) &&
                    s64 == (types[i] == BCSV_META_INT64 ? INT64_MIN : 7), "get_int64");
        TEST_ASSERT(bcsv_metadata_get_uint64(m, i, &u64) == (types[i] == BCSV_META_UINT64) &&
                    u64 == (types[i] == BCSV_META_UINT64 ? UINT64_MAX : 7), "get_uint64");
        TEST_ASSERT(bcsv_metadata_get_double(m, i, &d) == (types[i] == BCSV_META_DOUBLE) &&
                    d == (types[i] == BCSV_META_DOUBLE ? -0.5 : 7), "get_double");
        const void* data = bcsv_metadata_get_data(m, i, &data_len);
        const char* expected = types[i] == BCSV_META_STRING ? "a\0b" : types[i] == BCSV_META_JSON ? "{\"a\":1}"
                             : types[i] == BCSV_META_BYTES ? "\xFF\0" : NULL;
        const size_t expected_len = types[i] == BCSV_META_STRING ? 3 : types[i] == BCSV_META_JSON ? 7
                                  : types[i] == BCSV_META_BYTES ? 2 : 77;
        TEST_ASSERT(data_len == expected_len && (data != NULL) == (expected != NULL) &&
                    (!data || memcmp(data, expected, data_len) == 0), "get_data keeps length and NUL bytes");
        TEST_ASSERT((bcsv_last_error()[0] == '\0') == (expected != NULL), "a wrong type sets the error, success clears it");
    }

    /* Empty values are not NULL */
    size_t len = 77;
    TEST_ASSERT(bcsv_metadata_set_data(m, KEY("s"), BCSV_META_STRING, NULL, 0) &&
                bcsv_metadata_set_data(m, KEY("y"), BCSV_META_BYTES, NULL, 0), "empty values, replacing others");
    TEST_ASSERT(bcsv_metadata_get_data(m, 5, &len) != NULL && len == 0, "empty STRING");
    len = 77;
    TEST_ASSERT(bcsv_metadata_get_data(m, 7, &len) != NULL && len == 0, "empty BYTES");

    /* Absent keys are no error */
    bcsv_clear_last_error();
    TEST_ASSERT(bcsv_metadata_find(m, KEY("x")) == SIZE_MAX && !bcsv_metadata_remove(m, KEY("x")) &&
                bcsv_metadata_find(m, "", 0) == SIZE_MAX && bcsv_last_error()[0] == '\0', "absent keys");
    TEST_ASSERT(bcsv_metadata_remove(m, KEY("b")) && bcsv_metadata_find(m, KEY("d")) == 0, "remove moves the others");

    /* Refused, and nothing changes */
    bool out = false;
    FAILS(bcsv_metadata_set_null(m, "", 0), "key", "empty key");
    FAILS(bcsv_metadata_set_null(m, KEY("a\0b")), "key", "key with NUL");
    FAILS(bcsv_metadata_set_null(m, "k", SIZE_MAX), "longer than 1024", "key length that is no length");
    FAILS(bcsv_metadata_set_data(m, KEY("k"), BCSV_META_BYTES, "x", SIZE_MAX), "larger than 32 MiB", "value length that is no length");
    FAILS(bcsv_metadata_set_data(m, KEY("k"), BCSV_META_STRING, "\xFF", 1), "UTF-8", "STRING that is not UTF-8");
    FAILS(bcsv_metadata_set_data(m, KEY("k"), BCSV_META_INT64, "12345678", 8), "STRING, JSON or BYTES", "set_data with a scalar type");
    FAILS(bcsv_metadata_set_data(m, KEY("k"), BCSV_META_BYTES, NULL, 1), "NULL", "NULL data with a length");
    FAILS(bcsv_metadata_set_null(m, KEY("bcsv.unknown")), "reserved", "reserved key");
    FAILS(bcsv_metadata_set_bool(m, KEY("bcsv.col.0.unit"), true), "reserved", "reserved key with another type");
    FAILS(bcsv_metadata_set_null(m, NULL, 0), "NULL", "NULL key");
    FAILS(bcsv_metadata_get_bool(m, 99, &out), "out of range", "bad index");
    FAILS(bcsv_metadata_get_bool(m, 0, NULL), "NULL", "NULL out");
    FAILS(bcsv_metadata_get_data(m, 5, NULL), "NULL", "NULL len");
    FAILS(bcsv_metadata_key(m, 7, NULL), "out of range", "key of a bad index");
    FAILS(bcsv_metadata_type(m, 7) != (bcsv_meta_type_t)255, "out of range", "type of a bad index");
    TEST_ASSERT_EQ_INT(bcsv_metadata_count(m), 7, "nothing was added");
    bcsv_metadata_destroy(m);
    FAILS((bcsv_metadata_destroy(m), false), "already destroyed", "a second destroy is refused");

    /* Column selection */
    m = bcsv_metadata_create();
    set_text(m, "bcsv.col.0.unit", "s");
    set_text(m, "bcsv.col.2.unit", "m");
    set_text(m, "run", "7");
    const size_t sources[] = {2, SIZE_MAX, 2, 1};
    TEST_ASSERT(bcsv_metadata_select_columns(m, sources, 4), "select_columns");
    TEST_ASSERT(bcsv_metadata_count(m) == 3 && has_text(m, "bcsv.col.0.unit", "m") && has_text(m, "bcsv.col.2.unit", "m") &&
                has_text(m, "run", "7"), "attributes moved, the rest stayed");
    FAILS(bcsv_metadata_select_columns(m, NULL, 1), "NULL", "NULL sources");
    TEST_ASSERT(bcsv_metadata_select_columns(m, NULL, 0) && bcsv_metadata_count(m) == 1, "no columns");
    bcsv_metadata_destroy(m);

    /* NULL handles */
    bcsv_metadata_destroy(NULL);
    FAILS(bcsv_metadata_count(NULL) != 0, "NULL handle", "count(NULL)");
    FAILS(bcsv_metadata_find(NULL, KEY("a")) != SIZE_MAX, "NULL handle", "find(NULL)");
    FAILS(bcsv_metadata_set_null(NULL, KEY("a")), "NULL handle", "set_null(NULL)");
    FAILS(bcsv_metadata_remove(NULL, KEY("a")), "NULL handle", "remove(NULL)");
    FAILS(bcsv_metadata_select_columns(NULL, sources, 1), "NULL handle", "select_columns(NULL)");
}

/* Columns i (INT32), h (FLOAT16), a (FLOAT8_E4M3), b (FLOAT8_E5M2), s (STRING) */
static bcsv_layout_t create_v16_layout(void) {
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "i", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "h", BCSV_TYPE_FLOAT16);
    bcsv_layout_add_column(layout, 2, "a", BCSV_TYPE_FLOAT8_E4M3);
    bcsv_layout_add_column(layout, 3, "b", BCSV_TYPE_FLOAT8_E5M2);
    bcsv_layout_add_column(layout, 4, "s", BCSV_TYPE_STRING);
    return layout;
}

static bool write_v16_rows(bcsv_writer_t writer, int from, int to) {
    bcsv_row_t row = bcsv_writer_row(writer);
    bool ok = true;
    for (int r = from; r < to; ++r) {
        bcsv_row_set_int32(row, 0, r);
        bcsv_row_set_float16(row, 1, (float)(r % 100) / 4);
        bcsv_row_set_float8(row, 2, (float)(r % 8));
        bcsv_row_set_float8(row, 3, (float)-(r % 8));
        bcsv_row_set_string(row, 4, r % 3 ? "on" : "off");
        ok = bcsv_writer_next(writer) && ok;
    }
    return ok;
}

/* Number of rows if all have the values of write_v16_rows(), -1 for a wrong value or a read error.
 * get_double reads the small floats and the FLOAT columns that a conversion makes of them. */
static int read_v16_rows(bcsv_reader_t reader) {
    int r = 0;
    for (; bcsv_reader_next(reader); ++r) {
        const_bcsv_row_t row = bcsv_reader_row(reader);
        if (bcsv_row_get_int32(row, 0) != r || bcsv_row_get_double(row, 1) != (r % 100) / 4.0 ||
            bcsv_row_get_double(row, 2) != r % 8 || bcsv_row_get_double(row, 3) != -(r % 8) ||
            strcmp(bcsv_row_get_string(row, 4), r % 3 ? "on" : "off") != 0) return -1;
    }
    return bcsv_last_error()[0] == '\0' ? r : -1;
}

/* Two packets of 20 rows (stream files: 40 rows) with creation time 1234, header metadata
 * run="7", bcsv.col.0.unit="s", and footer metadata result="ok" unless it is a stream file. */
static bool write_v16_file(const char* path, const char* row_codec, int level, int flags) {
    bcsv_layout_t layout = create_v16_layout();
    bcsv_writer_t writer = bcsv_writer_create_ex(layout, row_codec);
    bcsv_metadata_t header = bcsv_metadata_create(), footer = bcsv_metadata_create();
    set_text(header, "run", "7");
    set_text(header, "bcsv.col.0.unit", "s");
    set_text(footer, "result", "ok");
    bool ok = bcsv_writer_set_metadata(writer, header) && bcsv_writer_set_creation_time(writer, 1234);
    bcsv_metadata_destroy(header);   /* the writer has a copy */
    ok = ok && bcsv_writer_open(writer, path, true, level, 64, (bcsv_file_flags_t)flags) && write_v16_rows(writer, 0, 20);
    bcsv_writer_flush(writer);
    ok = ok && write_v16_rows(writer, 20, 40);
    if (!(flags & BCSV_FLAG_STREAM_MODE)) ok = ok && bcsv_writer_set_footer_metadata(writer, footer);
    bcsv_metadata_destroy(footer);
    bcsv_clear_last_error();
    bcsv_writer_close(writer);
    ok = ok && bcsv_last_error()[0] == '\0';
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
    return ok;
}

static void test_metadata_in_files(void) {
    TEST_START("Metadata, footer and creation time in files");

    static const struct { const char* row_codec; int row_flag; } rows[] = {
        {"flat", 0}, {"zoh", BCSV_FLAG_ZOH}, {"delta", BCSV_FLAG_DELTA_ENCODING}, {"delta_sparse", BCSV_FLAG_DELTA_SPARSE}};
    static const struct { int level, flags; } files[] = {
        {0, BCSV_FLAG_NONE}, {1, BCSV_FLAG_NONE}, {1, BCSV_FLAG_BATCH_COMPRESS}, {1, BCSV_FLAG_STREAM_MODE},
#ifdef BCSV_HAS_ZSTD
        {3, BCSV_FLAG_BATCH_COMPRESS | BCSV_FLAG_ZSTD_COMPRESS},
#endif
    };
    char path[768];
    make_path(path, sizeof(path), "v16_metadata.bcsv");
    for (size_t c = 0; c < sizeof(rows) / sizeof(rows[0]); ++c) {
        for (size_t f = 0; f < sizeof(files) / sizeof(files[0]); ++f) {
            const bool stream = files[f].flags == BCSV_FLAG_STREAM_MODE;
            TEST_ASSERT(write_v16_file(path, rows[c].row_codec, files[f].level, files[f].flags), "write");
            bcsv_reader_t reader = bcsv_reader_create();
            TEST_ASSERT(bcsv_reader_open(reader, path), "open");
            TEST_ASSERT_EQ_INT(bcsv_reader_file_flags(reader) & ~BCSV_FLAG_SCHEMA_SECTION,
                               rows[c].row_flag | files[f].flags | BCSV_FLAG_HEADER_METADATA, "the file has the flags");
            TEST_ASSERT(bcsv_reader_has_footer(reader) == !stream, "has_footer");
            TEST_ASSERT(bcsv_reader_creation_time(reader) == 1234, "creation time");
            bcsv_metadata_t user = bcsv_reader_copy_metadata(reader);
            bcsv_metadata_t header = bcsv_reader_copy_header_metadata(reader);
            bcsv_metadata_t footer = bcsv_reader_copy_footer_metadata(reader);
            TEST_ASSERT_EQ_INT(read_v16_rows(reader), 40, "all values come back");
            bcsv_reader_destroy(reader);   /* the copies do not need it */
            TEST_ASSERT(bcsv_metadata_count(header) == 2 && has_text(header, "run", "7") && has_text(header, "bcsv.col.0.unit", "s"), "header metadata");
            TEST_ASSERT(bcsv_metadata_count(footer) == (stream ? 0u : 1u) && (stream || has_text(footer, "result", "ok")), "footer metadata");
            TEST_ASSERT(bcsv_metadata_count(user) == (stream ? 1u : 2u) && has_text(user, "run", "7"), "user pairs of both");
            bcsv_metadata_destroy(user);
            bcsv_metadata_destroy(header);
            bcsv_metadata_destroy(footer);
        }
    }

    /* Without an open file: empty, no error */
    bcsv_reader_t closed = bcsv_reader_create();
    bcsv_metadata_t none = bcsv_reader_copy_metadata(closed);
    TEST_ASSERT(none != NULL && bcsv_metadata_count(none) == 0 && !bcsv_reader_has_footer(closed) &&
                bcsv_last_error()[0] == '\0', "a reader without a file has no metadata");
    bcsv_metadata_destroy(none);
    bcsv_reader_destroy(closed);
    FAILS(bcsv_reader_has_footer(NULL), "NULL handle", "has_footer(NULL)");
    FAILS(bcsv_reader_creation_time(NULL) != 0, "NULL handle", "creation_time(NULL)");
    FAILS(bcsv_reader_copy_metadata(NULL) != NULL, "NULL handle", "copy_metadata(NULL)");
    FAILS(bcsv_reader_copy_header_metadata(NULL) != NULL, "NULL handle", "copy_header_metadata(NULL)");
    FAILS(bcsv_reader_copy_footer_metadata(NULL) != NULL, "NULL handle", "copy_footer_metadata(NULL)");
}

static void test_writer_settings(void) {
    TEST_START("Writer settings in the wrong state");

    char path[768], live[768];
    make_path(path, sizeof(path), "v16_settings.bcsv");
    make_path(live, sizeof(live), "v16_live.bcsv");
    bcsv_layout_t layout = create_v16_layout();
    bcsv_writer_t writer = bcsv_writer_create_ex(layout, "delta_sparse");
    bcsv_metadata_t m = bcsv_metadata_create(), empty = bcsv_metadata_create();
    set_text(m, "run", "7");

    FAILS(bcsv_writer_set_metadata(NULL, m), "NULL handle", "set_metadata without a writer");
    FAILS(bcsv_writer_set_metadata(writer, NULL), "metadata is NULL", "set_metadata(NULL)");
    FAILS(bcsv_writer_set_footer_metadata(NULL, m), "NULL handle", "set_footer_metadata without a writer");
    FAILS(bcsv_writer_set_footer_metadata(writer, NULL), "metadata is NULL", "set_footer_metadata(NULL)");
    FAILS(bcsv_writer_set_creation_time(NULL, 0), "NULL handle", "set_creation_time without a writer");

    /* Before open: a key in both, a column that does not exist, a stream file with footer metadata */
    TEST_ASSERT(bcsv_writer_set_footer_metadata(writer, m), "footer metadata before open");
    FAILS(bcsv_writer_set_metadata(writer, m), "run", "a key in header and footer is refused");
    FAILS(bcsv_writer_open(writer, path, true, 1, 64, BCSV_FLAG_STREAM_MODE), "footer", "a stream file has no footer metadata");
    TEST_ASSERT(!file_exists(path), "the refused open leaves no file");
    TEST_ASSERT(bcsv_writer_set_footer_metadata(writer, empty), "empty metadata removes what was set");
    TEST_ASSERT(bcsv_writer_set_metadata(writer, m), "now it can go to the header");
    bcsv_metadata_t column = bcsv_metadata_create();
    set_text(column, "bcsv.col.5.unit", "V");
    FAILS(bcsv_writer_set_metadata(writer, column), "column", "an attribute of a column that does not exist");
    bcsv_metadata_destroy(column);

    /* While a file is open; the file is interrupted after a flush */
    TEST_ASSERT(bcsv_writer_open(writer, path, true, 1, 64, BCSV_FLAG_BATCH_COMPRESS), "open");
    FAILS(bcsv_writer_set_metadata(writer, m), "before open", "header metadata after open");
    FAILS(bcsv_writer_set_creation_time(writer, 1), "before open", "creation time after open");
    FAILS(bcsv_writer_set_footer_metadata(writer, m), "run", "a header key in the footer");
    TEST_ASSERT(write_v16_rows(writer, 0, 20), "the refused calls do no harm");
    bcsv_writer_flush(writer);
    size_t size = 0;
    unsigned char* bytes = load_file(path, &size);
    TEST_ASSERT(bytes != NULL, "copy the unfinished file");
    if (bytes) store_file(live, bytes, size);
    free(bytes);
    bcsv_writer_close(writer);

    bcsv_reader_t reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open_ex(reader, live, true), "the interrupted file opens");
    TEST_ASSERT(!bcsv_reader_has_footer(reader) && bcsv_last_error()[0] == '\0', "it has no footer, which is no error");
    bcsv_metadata_t header = bcsv_reader_copy_header_metadata(reader), footer = bcsv_reader_copy_footer_metadata(reader);
    TEST_ASSERT(has_text(header, "run", "7") && bcsv_metadata_count(footer) == 0, "header metadata survives");
    TEST_ASSERT_EQ_INT(read_v16_rows(reader), 20, "all complete rows, no error at the end");
    bcsv_metadata_destroy(header);
    bcsv_metadata_destroy(footer);
    bcsv_reader_close(reader);

    /* close() forgot the metadata */
    TEST_ASSERT(bcsv_writer_open(writer, path, true, 1, 64, BCSV_FLAG_STREAM_MODE), "open the next file");
    FAILS(bcsv_writer_set_footer_metadata(writer, m), "stream", "footer metadata while a stream file is open");
    TEST_ASSERT(write_v16_rows(writer, 0, 1), "write a row");
    bcsv_writer_close(writer);
    TEST_ASSERT(bcsv_reader_open(reader, path), "open the next file for reading");
    TEST_ASSERT((bcsv_reader_file_flags(reader) & BCSV_FLAG_HEADER_METADATA) == 0, "it has no metadata");
    TEST_ASSERT(bcsv_reader_creation_time(reader) > 1700000000, "it has the time of its creation");

    bcsv_reader_destroy(reader);
    bcsv_metadata_destroy(m);
    bcsv_metadata_destroy(empty);
    bcsv_writer_destroy(writer);
    bcsv_layout_destroy(layout);
}

/* Is there a change that contains the text? */
static bool has_change(const bcsv_convert_report_t* report, const char* text) {
    for (size_t i = 0; i < report->change_count; ++i) {
        if (strstr(report->changes[i], text)) return true;
    }
    return false;
}

static int count_v16_rows(const char* path, int* flags) {
    bcsv_reader_t reader = bcsv_reader_create();
    const int rows = bcsv_reader_open(reader, path) ? read_v16_rows(reader) : -1;
    if (flags) *flags = bcsv_reader_file_flags(reader);
    bcsv_reader_destroy(reader);
    return rows;
}

static void test_convert_file(void) {
    TEST_START("bcsv_convert_file");

    char in[768], out[768];
    make_path(in, sizeof(in), "v16_in.bcsv");
    make_path(out, sizeof(out), "v16_out.bcsv");
#ifdef BCSV_HAS_ZSTD
    const int batch = BCSV_FLAG_BATCH_COMPRESS | BCSV_FLAG_ZSTD_COMPRESS;
#else
    const int batch = BCSV_FLAG_BATCH_COMPRESS;
#endif
    TEST_ASSERT(write_v16_file(in, "delta_sparse", 3, batch), "input: delta_sparse, metadata in header and footer");

    /* Without options: the same bytes */
    bcsv_convert_report_t report;
    memset(&report, 0, sizeof(report));
    report.struct_size = sizeof(report);
    TEST_ASSERT(bcsv_convert_file(in, out, NULL, &report), "convert with defaults");
    TEST_ASSERT(report.rows == 40 && report.packets_copied && report.change_count == 0 && bcsv_last_error()[0] == '\0', "report: a copy");
    size_t in_size = 0, out_size = 0;
    unsigned char *a = load_file(in, &in_size), *b = load_file(out, &out_size);
    TEST_ASSERT(a && b && in_size == out_size && memcmp(a, b, in_size) == 0, "identical bytes");
    free(a);
    free(b);

    /* creation_time replaces that of the input, 0 = unknown: then equal data gives equal bytes */
    bcsv_convert_options_t options;
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.overwrite = true;
    const uint64_t unknown = 0;
    options.creation_time = &unknown;
    TEST_ASSERT(bcsv_convert_file(in, out, &options, &report) && has_change(&report, "creation time: 1234 -> 0"), "creation time 0");
    a = load_file(out, &out_size);
    TEST_ASSERT(bcsv_convert_file(in, out, &options, NULL), "again");
    size_t again_size = 0;
    b = load_file(out, &again_size);
    TEST_ASSERT(a && b && again_size == out_size && memcmp(a, b, out_size) == 0, "identical bytes");
    free(a);
    free(b);
    TEST_ASSERT(bcsv_convert_file(in, out, NULL, NULL) == false, "without options the output exists");
    options.overwrite = false;
    options.creation_time = NULL;
    remove(out);
    TEST_ASSERT(bcsv_convert_file(in, out, &options, NULL), "NULL: that of the input");

    /* Refused: nothing is written, the report keeps its values */
    report.rows = 99;
    FAILS(bcsv_convert_file(in, out, NULL, &report), "exists", "an existing output is refused");
    TEST_ASSERT_EQ_INT(count_v16_rows(out, NULL), 40, "and unchanged");
    remove(out);
    options.target = BCSV_FORMAT_1_5;
    FAILS(bcsv_convert_file(in, out, &options, &report), "run", "1.5 has no metadata: the error names the keys");
    options.drop_metadata = true;
    FAILS(bcsv_convert_file(in, out, &options, &report), "a (", "1.5 has no small floats: the error names the columns");
    TEST_ASSERT(report.rows == 99 && !file_exists(out), "no output, report unchanged");

    /* To 1.5 */
    options.widen_small_floats = true;
    TEST_ASSERT(bcsv_convert_file(in, out, &options, &report), "convert to 1.5");
    TEST_ASSERT(report.rows == 40 && !report.packets_copied, "report: rows, not copied");
    TEST_ASSERT(has_change(&report, "row codec: delta_sparse -> delta") && has_change(&report, "metadata left out: run") &&
                has_change(&report, "column stored as float: h") && has_change(&report, "file version"), "report: changes");
    int flags = 0;
    TEST_ASSERT_EQ_INT(count_v16_rows(out, &flags), 40, "all values are the same");
    TEST_ASSERT_EQ_INT(flags, BCSV_FLAG_BATCH_COMPRESS | BCSV_FLAG_DELTA_ENCODING, "only flags of 1.5");
    a = load_file(out, &out_size);
    TEST_ASSERT(a && memcmp(a, "BCSV", 4) == 0 && a[12] == 1 && a[13] == 5, "magic and file version of 1.5");
    free(a);

    /* Back to 1.6 with every setting; the metadata can be destroyed at once */
    bcsv_metadata_t header = bcsv_metadata_create(), footer = bcsv_metadata_create();
    set_text(header, "bcsv.col.4.description", "state");
    set_text(footer, "checked", "yes");
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.row_codec = "zoh";
    options.file_codec = "packet_lz4";
    options.compression_level = 2;
    options.block_size_kb = 128;
    options.header_metadata = header;
    options.footer_metadata = footer;
    FAILS(bcsv_convert_file(out, out, &options, NULL), "is the input", "output = input");
    remove(in);
    TEST_ASSERT(bcsv_convert_file(out, in, &options, &report), "convert to 1.6, other codecs and metadata");
    bcsv_metadata_destroy(header);
    bcsv_metadata_destroy(footer);
    TEST_ASSERT(has_change(&report, "row codec: delta -> zoh") && has_change(&report, "header metadata") &&
                has_change(&report, "packet size: 65536 -> 131072"), "report: changes");
    bcsv_reader_t reader = bcsv_reader_create();
    TEST_ASSERT(bcsv_reader_open(reader, in), "open");
    TEST_ASSERT_EQ_INT(bcsv_reader_file_flags(reader) & ~BCSV_FLAG_SCHEMA_SECTION, BCSV_FLAG_ZOH | BCSV_FLAG_HEADER_METADATA, "flags");
    TEST_ASSERT(bcsv_reader_compression_level(reader) == 2 && bcsv_reader_creation_time(reader) == 1234, "level, creation time");
    header = bcsv_reader_copy_header_metadata(reader);
    footer = bcsv_reader_copy_footer_metadata(reader);
    TEST_ASSERT(has_text(header, "bcsv.col.4.description", "state") && has_text(footer, "checked", "yes"), "new metadata");
    TEST_ASSERT_EQ_INT(read_v16_rows(reader), 40, "all values are the same");
    bcsv_metadata_destroy(header);
    bcsv_metadata_destroy(footer);
    bcsv_reader_destroy(reader);

    /* Arguments */
    memset(&options, 0, sizeof(options));
    options.overwrite = true;
    FAILS(bcsv_convert_file(in, out, &options, NULL), "struct_size", "options without a size");
    options.struct_size = sizeof(options);
    report.struct_size = 0;
    FAILS(bcsv_convert_file(in, out, &options, &report), "struct_size", "report without a size");
    report.struct_size = sizeof(report);
    FAILS(bcsv_convert_file(NULL, out, &options, NULL), "in_filename", "NULL input");
    FAILS(bcsv_convert_file(in, NULL, &options, NULL), "out_filename", "NULL output");
    FAILS(bcsv_convert_file("/nowhere/x.bcsv", out, &options, NULL), "nowhere", "an input that does not exist");
    options.target = (bcsv_format_t)2;
    FAILS(bcsv_convert_file(in, out, &options, NULL), "target", "unknown target");
    options.target = BCSV_FORMAT_1_6;
    options.row_codec = "Delta";
    FAILS(bcsv_convert_file(in, out, &options, NULL), "row codec", "unknown row codec");
    options.row_codec = NULL;
    options.file_codec = "lz5";
    FAILS(bcsv_convert_file(in, out, &options, NULL), "file codec", "unknown file codec");
    options.file_codec = NULL;
    options.compression_level = -1;
    FAILS(bcsv_convert_file(in, out, &options, NULL), "compression", "negative level");
    options.compression_level = 0;
    options.block_size_kb = 1;
    FAILS(bcsv_convert_file(in, out, &options, NULL), "packet size", "packet size out of range");
    options.block_size_kb = 0;

    /* A program with older headers has smaller structs: what lies behind is not touched */
    options.struct_size = offsetof(bcsv_convert_options_t, target);
    options.target = (bcsv_format_t)2;
    remove(out);
    memset(&report, 0x55, sizeof(report));
    report.struct_size = offsetof(bcsv_convert_report_t, changes);
    TEST_ASSERT(bcsv_convert_file(in, out, &options, &report), "smaller structs are accepted");
    TEST_ASSERT(report.rows == 40 && report.change_count == (size_t)0x5555555555555555ull &&
                report.struct_size == offsetof(bcsv_convert_report_t, changes), "only the known fields are written");
    /* A program with newer headers has larger ones */
    struct { bcsv_convert_options_t known; char added[8]; } newer;
    memset(&newer, 0, sizeof(newer));
    newer.known.struct_size = sizeof(newer);
    newer.known.overwrite = true;
    TEST_ASSERT(bcsv_convert_file(in, out, &newer.known, NULL), "a larger struct is accepted");
    newer.added[0] = 1;
    FAILS(bcsv_convert_file(in, out, &newer.known, NULL), "does not have", "but not an unknown option that is set");
}

/* docs/ERROR_HANDLING.md, "Interrupted and damaged files" */
static void test_convert_interrupted_and_damaged(void) {
    TEST_START("bcsv_convert_file: interrupted and damaged files");

    char in[768], out[768];
    make_path(in, sizeof(in), "v16_broken.bcsv");
    make_path(out, sizeof(out), "v16_converted.bcsv");
    bcsv_convert_options_t options;
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    bcsv_convert_report_t report;
    memset(&report, 0, sizeof(report));
    report.struct_size = sizeof(report);
    static const int flags[] = {BCSV_FLAG_NONE, BCSV_FLAG_BATCH_COMPRESS, BCSV_FLAG_STREAM_MODE};
    for (size_t f = 0; f < 3; ++f) {
        TEST_ASSERT(write_v16_file(in, "delta", f == 1, flags[f]), "write");
        size_t size = 0;
        unsigned char* bytes = load_file(in, &size);
        TEST_ASSERT(bytes != NULL, "load");
        if (!bytes) return;

        /* Cut at every position: behind the header it is an interrupted recording */
        size_t header_size = 0;
        int wrong = 0, last_rows = 0;
        for (size_t cut = 0; cut < size; ++cut) {
            store_file(in, bytes, cut);
            remove(out);
            const bool ok = bcsv_convert_file(in, out, &options, &report);
            if (ok && header_size == 0) header_size = cut;
            if (ok != (header_size != 0) || file_exists(out) != ok) { ++wrong; continue; }
            if (!ok) { wrong += bcsv_last_error()[0] == '\0'; continue; }
            const int rows = count_v16_rows(out, NULL);
            if (rows != (int)report.rows || rows < last_rows || bcsv_last_error()[0] != '\0') ++wrong;
            if (flags[f] != BCSV_FLAG_STREAM_MODE && !has_change(&report, "no valid footer")) ++wrong;
            last_rows = rows;
        }
        TEST_ASSERT(wrong == 0 && header_size > 0, "every cut behind the header gives all complete rows without an error");
        TEST_ASSERT_EQ_INT(last_rows, flags[f] == BCSV_FLAG_STREAM_MODE ? 39 : 40, "the last cut has all complete rows");

        /* Change every byte: damage, with an error, and salvage is asked for */
        wrong = 0;
        for (size_t at = 0; at < size; ++at) {
            bytes[at] ^= 0x10;
            store_file(in, bytes, size);
            bytes[at] ^= 0x10;
            remove(out);
            const bool ok = bcsv_convert_file(in, out, &options, &report);
            if (ok || file_exists(out) || bcsv_last_error()[0] == '\0') {
                printf("    accepted: changed byte %d of %d\n", (int)at, (int)size);
                ++wrong;
            }
            options.salvage = true;
            if (bcsv_convert_file(in, out, &options, &report) != (at >= header_size) || (at >= header_size && count_v16_rows(out, NULL) != (int)report.rows)) {
                printf("    salvage: changed byte %d of %d\n", (int)at, (int)size);
                ++wrong;
            }
            options.salvage = false;
        }
        TEST_ASSERT_EQ_INT(wrong, 0, "every changed byte is an error; salvage converts the rows before it");
        free(bytes);
    }
}

static void test_csv_parse_error_count(void) {
    TEST_START("CSV parse error count");

    char path[768];
    make_path(path, sizeof(path), "v16_errors.csv");
    static const char text[] = "i,x\n1,2.5\nabc,oops\n3\n4,5\n";
    store_file(path, (const unsigned char*)text, sizeof(text) - 1);
    bcsv_layout_t layout = bcsv_layout_create();
    bcsv_layout_add_column(layout, 0, "i", BCSV_TYPE_INT32);
    bcsv_layout_add_column(layout, 1, "x", BCSV_TYPE_FLOAT16);
    bcsv_csv_reader_t reader = bcsv_csv_reader_create(layout, ',', '.');
    TEST_ASSERT(bcsv_csv_reader_open(reader, path, true), "open");
    TEST_ASSERT(bcsv_csv_reader_next(reader) && bcsv_csv_reader_parse_error_count(reader) == 0, "a good line");
    TEST_ASSERT(bcsv_csv_reader_next(reader) && bcsv_csv_reader_parse_error_count(reader) == 2, "two bad cells");
    TEST_ASSERT(bcsv_csv_reader_next(reader) && bcsv_csv_reader_parse_error_count(reader) == 3 &&
                bcsv_row_get_int32(bcsv_csv_reader_row(reader), 0) == 4, "a skipped line");
    bcsv_csv_reader_destroy(reader);
    bcsv_layout_destroy(layout);
    FAILS(bcsv_csv_reader_parse_error_count(NULL) != 0, "NULL handle", "parse_error_count(NULL)");
}

/* ══════════════════════════════════════════════════════════════════ */
int main(void) {
    printf("BCSV C API Full Test Suite (Item 15)\n");
    printf("=====================================\n");

    ensure_tmp_dir();

    /* Version */
    test_version_api();

    /* Layout extended */
    test_layout_extended();

    /* Row: all types */
    test_row_all_types();
    test_small_floats();
    test_void_column();
    test_row_vectorized_all_types();
    test_row_string_edge_cases();

    /* File flags */
    test_file_flags();

    /* Flat writer/reader */
    test_writer_reader_roundtrip(WT_FLAT, "Flat", 20);

    /* ZoH writer/reader */
    test_writer_reader_roundtrip(WT_ZOH, "ZoH", 20);

    /* Delta writer/reader */
    test_writer_reader_roundtrip(WT_DELTA, "Delta", 20);

    /* Random access */
    test_random_access();

    /* Writer write(external row) */
    test_writer_write_external_row();

    /* Error msg and compression */
    test_error_msg_and_compression();

    /* Reader open_ex */
    test_reader_open_ex();
    test_reader_open_stream_file();
    test_reader_open_ex_unclosed();

    /* CSV */
    test_csv_roundtrip();
    test_csv_delimiter();
    test_csv_accessors();
    test_csv_write_external_row();

    /* Cross-format */
    test_cross_format();

    /* Row codec selection */
    test_row_codec_selection_and_flags();
#ifdef BCSV_HAS_ZSTD
    test_zstd();
#endif

    /* Multi-packet */
    test_multi_packet();

    /* NULL safety */
    test_null_handles();

    /* Row column_count */
    test_row_column_count();

    /* Row Visit API */
    test_row_visit_const();
    test_visit_on_reader_rows();

    /* Sampler API */
    test_sampler_basic();
    test_sampler_selection();
    test_sampler_combined();
    test_sampler_compile_error();

    /* Review-fix regressions */
    test_error_channel_regressions();
    test_null_safety_extended();
    test_row_set_and_array_safety();
    test_contracts_regressions();

    /* 1.6 */
    test_metadata_object();
    test_metadata_in_files();
    test_writer_settings();
    test_convert_file();
    test_convert_interrupted_and_damaged();
    test_csv_parse_error_count();

    cleanup_tmp_dir();

    /* Summary */
    printf("\n=====================================\n");
    printf("Test Results: %d/%d tests passed\n", tests_passed, tests_run);
    if (tests_passed == tests_run) {
        printf("🎉 All C API tests passed!\n");
        return 0;
    } else {
        printf("❌ %d tests FAILED\n", tests_run - tests_passed);
        return 1;
    }
}
