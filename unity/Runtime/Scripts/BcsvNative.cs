// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
// Full P/Invoke coverage matching csharp/src/Bcsv/NativeMethods.cs.

using System;
using System.Runtime.InteropServices;
using UnityEngine.Scripting;

namespace BCSV
{
    public enum ColumnType
    {
        Bool   = 0,
        UInt8  = 1,
        UInt16 = 2,
        UInt32 = 3,
        UInt64 = 4,
        Int8   = 5,
        Int16  = 6,
        Int32  = 7,
        Int64  = 8,
        Float  = 9,
        Double = 10,
        String = 11,
        /// <summary>IEEE binary16. Since 1.6.</summary>
        Float16     = 12,
        /// <summary>OCP 8-bit float without infinity. Since 1.6.</summary>
        Float8E4M3  = 13,
        /// <summary>OCP 8-bit float with infinity. Since 1.6.</summary>
        Float8E5M2  = 14
    }

    [System.Flags]
    public enum FileFlags
    {
        None           = 0,
        /// <summary>
        /// Zero-order-hold row codec. <b>Output-only.</b>
        /// </summary>
        /// <remarks>
        /// Reported by <see cref="BcsvReader.FileFlags"/> and
        /// <see cref="BcsvWriter.FileFlags"/>, and ignored when passed to
        /// <c>BcsvWriter.Open</c>: the row-codec bits are set from the codec name given
        /// to the <see cref="BcsvWriter"/> constructor, so that the header cannot claim
        /// a codec the rows were not written with. Pass <c>"zoh"</c> there instead.
        /// </remarks>
        ZeroOrderHold  = 1 << 0,
        NoFileIndex    = 1 << 1,
        StreamMode     = 1 << 2,
        BatchCompress  = 1 << 3,
        /// <summary>
        /// Delta + variable-length row codec. <b>Output-only</b>, on the same terms as
        /// <see cref="ZeroOrderHold"/> — pass <c>"delta"</c> to the
        /// <see cref="BcsvWriter"/> constructor.
        /// </summary>
        DeltaEncoding  = 1 << 4,
        /// <summary>Column names and types are compressed. <b>Output-only</b>, set by the writer. Since 1.6.</summary>
        SchemaSection  = 1 << 5,
        /// <summary>
        /// Delta row codec in which idle columns cost nothing. <b>Output-only</b>, on the
        /// same terms as <see cref="ZeroOrderHold"/> — pass <c>"delta_sparse"</c> to the
        /// <see cref="BcsvWriter"/> constructor. Since 1.6.
        /// </summary>
        DeltaSparse    = 1 << 6,
        /// <summary>With <see cref="BatchCompress"/>: compress with zstd instead of LZ4. Since 1.6.</summary>
        ZstdCompress   = 1 << 7,
        /// <summary>The header has metadata. <b>Output-only</b>, set by the writer. Since 1.6.</summary>
        HeaderMetadata = 1 << 8,
    }

    public enum SamplerMode
    {
        Truncate = 0,
        Expand   = 1,
    }

    /// <summary>Which programs can read the output of <see cref="BcsvFile.Convert"/>.</summary>
    public enum BcsvFormat
    {
        /// <summary>bcsv 1.6 and later.</summary>
        V1_6 = 0,
        /// <summary>Every program of bcsv 1.5, too.</summary>
        V1_5 = 1,
    }

    // Type of a metadata value: the type code in the file.
    internal enum BcsvMetaType
    {
        Null   = 0,
        Bool   = 1,
        Int64  = 2,
        UInt64 = 3,
        Double = 4,
        String = 5,
        Json   = 6,
        Bytes  = 7,
    }

    [Preserve]
    internal static class NativeMethods
    {
        const string Lib = "bcsv_c_api";

        // ── Version ────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_version();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int bcsv_version_major();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int bcsv_version_minor();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int bcsv_version_patch();

        // ── Error ──────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_last_error();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_clear_last_error();

        // ── Lifecycle ──────────────────────────────────────────────────
        // Bulk teardown of every live handle (close writers, free everything).
        // Call only once per process, when the host is done with BCSV for good —
        // typically from an atexit/AppDomain hook. Idempotent; destroys of
        // handles taken before shutdown become logged no-ops afterwards.
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_shutdown();

        // ── Layout ─────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_layout_create();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_layout_clone(nint layout);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_layout_destroy(nint layout);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_layout_has_column(nint layout,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string name);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_layout_column_count(nint layout);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        internal static extern nuint bcsv_layout_column_index(nint layout,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string name);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_layout_column_name(nint layout, nuint index);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern ColumnType bcsv_layout_column_type(nint layout, nuint index);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_layout_set_column_name(nint layout, nuint index,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string name);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_layout_set_column_type(nint layout, nuint index, ColumnType type);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_layout_add_column(nint layout, nuint index,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string name, ColumnType type);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_layout_remove_column(nint layout, nuint index);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_layout_clear(nint layout);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_layout_is_compatible(nint layout1, nint layout2);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_layout_assign(nint dest, nint src);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_layout_column_count_by_type(nint layout, ColumnType type);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_layout_to_string(nint layout);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_layout_row_data_size(nint layout);

        // ── Reader ─────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_reader_create();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_reader_destroy(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_reader_open(nint reader,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string filename);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_reader_open_ex(nint reader,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string filename,
            [MarshalAs(UnmanagedType.U1)] bool rebuildFooter);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_reader_close(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_reader_is_open(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_reader_filename(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_reader_layout(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_reader_next(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_reader_read(nint reader, nuint index);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_reader_row(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_reader_index(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_reader_count_rows(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_reader_error_msg(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern byte bcsv_reader_compression_level(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int bcsv_reader_file_flags(nint reader);

        // ── Writer ─────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        internal static extern nint bcsv_writer_create_ex(nint layout,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string rowCodec);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_writer_destroy(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_writer_close(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_writer_flush(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_writer_flush_async(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_open(nint writer,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string filename,
            [MarshalAs(UnmanagedType.U1)] bool overwrite,
            int compress, int blockSizeKb, int flags);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_is_open(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_is_poisoned(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_writer_filename(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_writer_layout(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_next(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_write(nint writer, nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_writer_row(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_writer_index(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_writer_error_msg(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern byte bcsv_writer_compression_level(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int bcsv_writer_file_flags(nint writer);

        // ── Row ────────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_row_create(nint layout);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_row_clone(nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_destroy(nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_clear(nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_assign(nint dest, nint src);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_row_layout(nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_row_column_count(nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_row_to_string(nint row);

        // Scalar getters
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_get_bool(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern byte bcsv_row_get_uint8(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern ushort bcsv_row_get_uint16(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern uint bcsv_row_get_uint32(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern ulong bcsv_row_get_uint64(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern sbyte bcsv_row_get_int8(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern short bcsv_row_get_int16(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern int bcsv_row_get_int32(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern long bcsv_row_get_int64(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern float bcsv_row_get_float(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern double bcsv_row_get_double(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern float bcsv_row_get_float16(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern float bcsv_row_get_float8(nint row, int col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_row_get_string(nint row, int col);

        // Checked scalar getters: strict type match (see bcsv_c_api.h, ADR-0006).
        // false → *out untouched, error channel set. Use ThrowIfError to surface.
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_bool(nint row, int col, out bool value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_uint8(nint row, int col, out byte value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_uint16(nint row, int col, out ushort value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_uint32(nint row, int col, out uint value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_uint64(nint row, int col, out ulong value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_int8(nint row, int col, out sbyte value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_int16(nint row, int col, out short value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_int32(nint row, int col, out int value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_int64(nint row, int col, out long value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_float(nint row, int col, out float value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_double(nint row, int col, out double value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_float16(nint row, int col, out float value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_float8(nint row, int col, out float value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_row_try_get_string(nint row, int col, out IntPtr value);

        // Scalar setters
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_bool(nint row, int col, [MarshalAs(UnmanagedType.U1)] bool value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint8(nint row, int col, byte value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint16(nint row, int col, ushort value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint32(nint row, int col, uint value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint64(nint row, int col, ulong value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int8(nint row, int col, sbyte value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int16(nint row, int col, short value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int32(nint row, int col, int value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int64(nint row, int col, long value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_float(nint row, int col, float value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_double(nint row, int col, double value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_float16(nint row, int col, float value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_float8(nint row, int col, float value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        internal static extern void bcsv_row_set_string(nint row, int col,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string value);

        // Array getters
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_bool_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_uint8_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_uint16_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_uint32_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_uint64_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_int8_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_int16_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_int32_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_int64_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_float_array(nint row, int startCol, IntPtr dst, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_get_double_array(nint row, int startCol, IntPtr dst, nuint count);

        // Array setters
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_bool_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint8_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint16_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint32_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_uint64_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int8_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int16_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int32_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_int64_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_float_array(nint row, int startCol, IntPtr src, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_row_set_double_array(nint row, int startCol, IntPtr src, nuint count);

        // ── CSV Reader ─────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_csv_reader_create(nint layout, byte delimiter, byte decimalSep);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_csv_reader_destroy(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_reader_open(nint reader,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string filename,
            [MarshalAs(UnmanagedType.U1)] bool hasHeader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_csv_reader_close(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_reader_is_open(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_csv_reader_layout(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_reader_next(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_csv_reader_row(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_csv_reader_index(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_csv_reader_error_msg(nint reader);

        // ── CSV Writer ─────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_csv_writer_create(nint layout, byte delimiter, byte decimalSep);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_csv_writer_destroy(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_writer_open(nint writer,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string filename,
            [MarshalAs(UnmanagedType.U1)] bool overwrite,
            [MarshalAs(UnmanagedType.U1)] bool includeHeader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_csv_writer_close(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_writer_is_open(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_csv_writer_layout(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_writer_next(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_csv_writer_write(nint writer, nint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_csv_writer_row(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_csv_writer_index(nint writer);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_csv_writer_error_msg(nint writer);

        // ── Sampler ────────────────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_sampler_create(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_sampler_destroy(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_sampler_set_conditional(nint sampler,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string expr);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_sampler_set_selection(nint sampler,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string expr);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_sampler_get_conditional(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_sampler_get_selection(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_sampler_set_mode(nint sampler, SamplerMode mode);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern SamplerMode bcsv_sampler_get_mode(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_sampler_next(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_sampler_row(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_sampler_output_layout(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_sampler_source_row_pos(nint sampler);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_sampler_error_msg(nint sampler);

        // ── Columnar Bulk I/O ──────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_reader_read_columns(nint reader, IntPtr[] bufs,
            nuint numCols, nuint maxRows);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_reader_column_string(nint reader, nuint col, nuint row);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_reader_column_string_count(nint reader, nuint col);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_reader_column_strings_packed(nint reader, nuint col,
            IntPtr outBuf, nuint bufSize);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_write_columns(nint writer, IntPtr[] bufs,
            nuint numCols, nuint numRows);

        // ── Metadata, convert (1.6) ────────────────────────────────────────
        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_metadata_create();

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern void bcsv_metadata_destroy(nint metadata);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_metadata_count(nint metadata);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_metadata_key(nint metadata, nuint index, out nuint len);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern BcsvMetaType bcsv_metadata_type(nint metadata, nuint index);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_get_bool(nint metadata, nuint index,
            [MarshalAs(UnmanagedType.U1)] out bool value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_get_int64(nint metadata, nuint index, out long value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_get_uint64(nint metadata, nuint index, out ulong value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_get_double(nint metadata, nuint index, out double value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern IntPtr bcsv_metadata_get_data(nint metadata, nuint index, out nuint len);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_set_null(nint metadata, byte[] key, nuint keyLen);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_set_bool(nint metadata, byte[] key, nuint keyLen,
            [MarshalAs(UnmanagedType.U1)] bool value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_set_int64(nint metadata, byte[] key, nuint keyLen, long value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_set_uint64(nint metadata, byte[] key, nuint keyLen, ulong value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_set_double(nint metadata, byte[] key, nuint keyLen, double value);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_set_data(nint metadata, byte[] key, nuint keyLen,
            BcsvMetaType type, byte[] data, nuint len);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_metadata_select_columns(nint metadata, nuint[] sources, nuint count);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_reader_has_footer(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern ulong bcsv_reader_creation_time(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_reader_copy_metadata(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_reader_copy_header_metadata(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nint bcsv_reader_copy_footer_metadata(nint reader);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_set_metadata(nint writer, nint metadata);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_set_footer_metadata(nint writer, nint metadata);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_writer_set_creation_time(nint writer, ulong epochSeconds);

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl)]
        internal static extern nuint bcsv_csv_reader_parse_error_count(nint reader);

        // bcsv_convert_options_t and bcsv_convert_report_t; a C bool is one byte.
        [StructLayout(LayoutKind.Sequential)]
        internal struct ConvertOptions
        {
            public nuint struct_size;
            public IntPtr row_codec, file_codec;
            public nint header_metadata, footer_metadata;
            public BcsvFormat target;
            public int compression_level, block_size_kb;
            public byte drop_metadata, widen_small_floats, salvage, overwrite;
            public IntPtr creation_time;   // const uint64_t*
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct ConvertReport
        {
            public nuint struct_size;
            public ulong rows;
            public IntPtr changes;
            public nuint change_count;
            public byte packets_copied;
        }

        [DllImport(Lib, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        [return: MarshalAs(UnmanagedType.U1)]
        internal static extern bool bcsv_convert_file(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string inFilename,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outFilename,
            ref ConvertOptions options, ref ConvertReport report);

        // ── Helpers ────────────────────────────────────────────────────
        internal static string PtrToStringUtf8(IntPtr ptr)
        {
            if (ptr == IntPtr.Zero) return string.Empty;
            try { return Marshal.PtrToStringUTF8(ptr) ?? string.Empty; }
            // Mono throws for bytes that are not UTF-8, which a C or C++ writer can
            // store; .NET replaces them with U+FFFD, and so does this.
            catch (Exception) { return ReplaceInvalidUtf8(ptr); }
        }

        private static unsafe string ReplaceInvalidUtf8(IntPtr ptr)
        {
            var bytes = (byte*)ptr;
            int length = 0;
            while (bytes[length] != 0) length++;
            return System.Text.Encoding.UTF8.GetString(bytes, length);
        }

        /// <summary>Filename helper: C API returns wchar_t* on Windows, char* elsewhere.</summary>
        internal static string PtrToStringAuto(IntPtr ptr)
        {
            if (ptr == IntPtr.Zero) return string.Empty;
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
            return Marshal.PtrToStringUni(ptr) ?? string.Empty;
#else
            return PtrToStringUtf8(ptr);
#endif
        }

        internal static void ThrowIfError(string context)
        {
            var errPtr = bcsv_last_error();
            var err = PtrToStringUtf8(errPtr);
            if (!string.IsNullOrEmpty(err))
            {
                bcsv_clear_last_error();
                throw new BcsvException($"{context}: {err}");
            }
        }

        /// <summary>
        /// Why the last native call on this thread failed; never empty. Read it before
        /// any other native call: nearly all of them reset the channel, the
        /// bcsv_*_error_msg getters included. Those getters are no substitute either:
        /// a handle keeps the text of an older failure when a call is refused before
        /// it reaches the handle.
        /// </summary>
        internal static string LastError()
        {
            var err = PtrToStringUtf8(bcsv_last_error());
            return string.IsNullOrEmpty(err) ? "the native library gave no reason" : err;
        }

        internal static void ThrowLastError(string message) =>
            throw new BcsvException($"{message}: {LastError()}");

        /// <summary>
        /// Why the bcsv_*_close call just made on this thread could not finish its file,
        /// or null if it did. A call the library ignored because the handle is already
        /// gone (bcsv_shutdown closed it) lost nothing and is not an error.
        /// </summary>
        internal static string CloseError()
        {
            var err = PtrToStringUtf8(bcsv_last_error());
            return string.IsNullOrEmpty(err) || err.EndsWith("(call ignored)", StringComparison.Ordinal)
                ? null : err;
        }
    }

}