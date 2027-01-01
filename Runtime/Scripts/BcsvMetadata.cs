// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;

namespace BCSV
{
    /// <summary>A metadata value that is JSON text. It is stored as written, not parsed.</summary>
    public readonly struct BcsvJson
    {
        public BcsvJson(string text) => Text = text ?? throw new ArgumentNullException(nameof(text));
        public string Text { get; }
        public override string ToString() => Text;
    }

    /// <summary>
    /// The typed key/value pairs of the header or the footer of a file: a managed copy,
    /// which needs no disposing.
    /// </summary>
    /// <remarks>
    /// <para>
    /// A value is null, bool, long, ulong, double, string, <see cref="BcsvJson"/> or byte[].
    /// Smaller integers are stored as long and float as double, so that a value reads back
    /// as it was set. The types are strict: a long is not a ulong.
    /// </para>
    /// <para>
    /// Keys that start with "bcsv." are reserved, for the attributes of columns and for
    /// provenance. Keys and types are checked where the metadata is handed to a writer or
    /// to <see cref="BcsvFile.Convert"/>. To pass on keys that only a newer release knows,
    /// use <see cref="BcsvWriter.CopyMetadata"/>.
    /// </para>
    /// </remarks>
    public sealed class BcsvMetadata : IEnumerable<KeyValuePair<string, object>>
    {
        private readonly SortedDictionary<string, object> _values = new SortedDictionary<string, object>(StringComparer.Ordinal);

        // Strict: a lone surrogate throws instead of becoming U+FFFD in the file.
        private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);

        public int Count => _values.Count;

        /// <summary>
        /// Getting an absent key throws KeyNotFoundException. Setting null stores a null
        /// value; it does not remove the key.
        /// </summary>
        public object this[string key]
        {
            get => _values[key];
            set => _values[key] = Stored(value);
        }

        public bool ContainsKey(string key) => _values.ContainsKey(key);
        public bool Remove(string key) => _values.Remove(key);

        /// <summary>True if the key is there and its value is a <typeparamref name="T"/>.</summary>
        public bool TryGet<T>(string key, [MaybeNullWhen(false)] out T value)
        {
            if (_values.TryGetValue(key, out var stored) && stored is T typed)
            {
                value = typed;
                return true;
            }
            value = default;
            return false;
        }

        /// <summary>
        /// Sets the key "bcsv.col.&lt;column&gt;.&lt;attribute&gt;". Attributes: "unit", "description"
        /// (string), "index", "volatile", "monotonic", "ordered", "source_nullable" (bool) and
        /// "nulls_filled" (ulong).
        /// </summary>
        public void SetColumn(int column, string attribute, object value) => this[ColumnKey(column, attribute)] = value;

        public bool TryGetColumn<T>(int column, string attribute, [MaybeNullWhen(false)] out T value) =>
            TryGet(ColumnKey(column, attribute), out value);

        private static string ColumnKey(int column, string attribute) =>
            "bcsv.col." + column.ToString(CultureInfo.InvariantCulture) + "." + attribute;

        public IEnumerator<KeyValuePair<string, object>> GetEnumerator() => _values.GetEnumerator();
        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

        // Only the types that a file has.
        private static object Stored(object value) => value switch
        {
            null or bool or long or ulong or double or string or BcsvJson or byte[] => value,
            sbyte v => (long)v,
            byte v => (long)v,
            short v => (long)v,
            ushort v => (long)v,
            int v => (long)v,
            uint v => (long)v,
            float v => (double)v,
            _ => throw new ArgumentException($"A metadata value cannot be a {value.GetType().Name}", nameof(value)),
        };

        // ── Native objects ─────────────────────────────────────────────────

        /// <summary>Copies a native object, which the caller of a bcsv_reader_copy_* owns, and destroys it.</summary>
        internal static BcsvMetadata Take(nint native, string context)
        {
            if (native == 0) NativeMethods.ThrowLastError(context);
            try
            {
                var result = new BcsvMetadata();
                int count = (int)NativeMethods.bcsv_metadata_count(native);
                for (nuint i = 0; i < (nuint)count; i++)
                {
                    var key = NativeMethods.bcsv_metadata_key(native, i, out var length);
                    result._values[Utf8.GetString(Bytes(key, length))] = Value(native, i);
                }
                return result;
            }
            finally { NativeMethods.bcsv_metadata_destroy(native); }
        }

        private static byte[] Bytes(IntPtr data, nuint length)
        {
            var bytes = new byte[(int)length];
            if (bytes.Length > 0) Marshal.Copy(data, bytes, 0, bytes.Length);
            return bytes;
        }

        private static object Value(nint native, nuint index)
        {
            var type = NativeMethods.bcsv_metadata_type(native, index);
            switch (type)
            {
                case BcsvMetaType.Null:
                    return null;
                case BcsvMetaType.Bool:
                    NativeMethods.bcsv_metadata_get_bool(native, index, out var b);
                    return b;
                case BcsvMetaType.Int64:
                    NativeMethods.bcsv_metadata_get_int64(native, index, out var i);
                    return i;
                case BcsvMetaType.UInt64:
                    NativeMethods.bcsv_metadata_get_uint64(native, index, out var u);
                    return u;
                case BcsvMetaType.Double:
                    NativeMethods.bcsv_metadata_get_double(native, index, out var d);
                    return d;
            }
            var data = NativeMethods.bcsv_metadata_get_data(native, index, out var length);
            var bytes = Bytes(data, length);
            return type switch
            {
                BcsvMetaType.String => Utf8.GetString(bytes),
                BcsvMetaType.Json => new BcsvJson(Utf8.GetString(bytes)),
                _ => bytes,
            };
        }

        /// <summary>A native copy, which the caller destroys.</summary>
        internal nint ToNative()
        {
            nint native = NativeMethods.bcsv_metadata_create();
            if (native == 0) NativeMethods.ThrowLastError("Metadata");
            try
            {
                foreach (var pair in _values) Add(native, pair.Key, pair.Value);
                return native;
            }
            catch
            {
                NativeMethods.bcsv_metadata_destroy(native);
                throw;
            }
        }

        private static void Add(nint native, string key, object value)
        {
            var k = Utf8.GetBytes(key);
            var n = (nuint)k.Length;
            bool ok = value switch
            {
                null => NativeMethods.bcsv_metadata_set_null(native, k, n),
                bool v => NativeMethods.bcsv_metadata_set_bool(native, k, n, v),
                long v => NativeMethods.bcsv_metadata_set_int64(native, k, n, v),
                ulong v => NativeMethods.bcsv_metadata_set_uint64(native, k, n, v),
                double v => NativeMethods.bcsv_metadata_set_double(native, k, n, v),
                string v => AddData(native, k, BcsvMetaType.String, Utf8.GetBytes(v)),
                BcsvJson v => AddData(native, k, BcsvMetaType.Json, Utf8.GetBytes(v.Text ?? string.Empty)),
                _ => AddData(native, k, BcsvMetaType.Bytes, (byte[])value),
            };
            if (!ok) NativeMethods.ThrowLastError($"Metadata key '{key}'");
        }

        private static bool AddData(nint native, byte[] key, BcsvMetaType type, byte[] data) =>
            NativeMethods.bcsv_metadata_set_data(native, key, (nuint)key.Length, type, data, (nuint)data.Length);
    }
}
