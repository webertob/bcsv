// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace BCSV
{
    /// <summary>
    /// Whether the wrapper that lent a row or layout still has its native memory. A
    /// lender takes a slot of a static table on its first loan and clears it in
    /// Dispose(), which its finalizer runs too. A borrower keeps the slot and the
    /// number the slot then held, so that BcsvRow stays an unmanaged struct, and
    /// compares them before each native call: one array read, no lock, no GC handle.
    /// </summary>
    internal readonly struct NativeLease
    {
        private static readonly object Gate = new object();
        private static readonly Stack<int> FreeSlots = new Stack<int>();
        // Grows by copy, published by the volatile write; read without the lock.
        // Slot 0 keeps holding 0, which makes default(NativeLease) pass the checks.
        private static volatile long[] _current = new long[1];
        // As _current for the loans of a writer, else 0: rows of a reader or sampler are
        // read-only, and a setter learns that from the one array read it needs anyway.
        private static volatile long[] _writable = new long[1];
        private static int _used = 1;
        private static long _lastNumber;

        private readonly long _number;   // never used twice
        private readonly int _slot;

        private NativeLease(long number, int slot)
        {
            _number = number;
            _slot = slot;
        }

        internal bool IsNone => _number == 0;

        internal bool IsCurrent
        {
            [MethodImpl(MethodImplOptions.AggressiveInlining)]
            get => _current[_slot] == _number;
        }

        internal bool IsWritable
        {
            [MethodImpl(MethodImplOptions.AggressiveInlining)]
            get => _writable[_slot] == _number;
        }

        internal static NativeLease Open(bool writable = false)
        {
            lock (Gate)
            {
                int slot;
                if (FreeSlots.Count > 0)
                {
                    slot = FreeSlots.Pop();
                }
                else
                {
                    slot = _used++;
                    if (slot == _current.Length)
                    {
                        var grown = new long[slot * 2 + 16];
                        Array.Copy(_current, grown, slot);
                        _current = grown;
                        var grownWritable = new long[grown.Length];
                        Array.Copy(_writable, grownWritable, slot);
                        _writable = grownWritable;
                    }
                }
                _current[slot] = ++_lastNumber;
                _writable[slot] = writable ? _lastNumber : 0;
                return new NativeLease(_lastNumber, slot);
            }
        }

        internal void Close()
        {
            if (_number == 0) return;
            lock (Gate)
            {
                if (_current[_slot] != _number) return;   // closed before
                _current[_slot] = 0;
                _writable[_slot] = 0;
                FreeSlots.Push(_slot);
            }
        }

        [DoesNotReturn]
        internal static void ThrowEnded() => throw new ObjectDisposedException(null,
            "The reader, writer or sampler this was borrowed from has been disposed, or the sampler got a new expression.");
    }

    /// <summary>
    /// Provides typed get/set access to a single BCSV row.
    /// Non-owning wrapper — always references the internal row of a reader, writer or
    /// sampler. Using the row after that object was disposed or finalized throws
    /// ObjectDisposedException. The row does not keep it alive.
    /// The rows of the readers and of the sampler are read-only: their setters and
    /// Clear() throw InvalidOperationException. Those of the writers can be changed.
    /// </summary>
    public readonly struct BcsvRow
    {
        private readonly nint _handle;
        private readonly NativeLease _lease;   // none only in default(BcsvRow)

        internal BcsvRow(nint handle, NativeLease lease)
        {
            _handle = handle;
            _lease = lease;
        }

        /// <summary>The native row, to pass to the library: throws if its owner is gone.</summary>
        internal nint Handle
        {
            [MethodImpl(MethodImplOptions.AggressiveInlining)]
            get
            {
                if (!_lease.IsCurrent) NativeLease.ThrowEnded();
                return _handle;
            }
        }

        // The native row, to change. The next row of a reader reuses the cells that did
        // not change, so a value set there would reappear in later rows.
        private nint WritableHandle
        {
            [MethodImpl(MethodImplOptions.AggressiveInlining)]
            get
            {
                if (!_lease.IsWritable) ThrowNotWritable(_lease);
                return _handle;
            }
        }

        [DoesNotReturn]
        private static void ThrowNotWritable(NativeLease lease)
        {
            if (!lease.IsCurrent) NativeLease.ThrowEnded();
            throw new InvalidOperationException(
                "The row of a reader or sampler is read-only. Set the values on a writer's Row.");
        }

        /// <summary>For comparing only, never for a native call.</summary>
        internal nint RawHandle => _handle;

        public int ColumnCount => (int)NativeMethods.bcsv_row_column_count(Handle);

        // ── Typed getters ──────────────────────────────────────────────
        // Strict type checks at native speed (ADR-0006): a wrong-type column
        // throws BcsvException instead of silently returning 0/false/null as
        // versions up to 1.5.19 did. GetDouble additionally widens every type
        // that converts losslessly (bool, all int/uint up to 32 bit, all smaller floats);
        // int64/uint64/string columns stay an error. Success path is one
        // P/Invoke call — the error channel is consulted only when the native
        // layer rejects the request.
        public bool GetBool(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_bool(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public byte GetUInt8(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_uint8(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public ushort GetUInt16(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_uint16(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public uint GetUInt32(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_uint32(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public ulong GetUInt64(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_uint64(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public sbyte GetInt8(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_int8(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public short GetInt16(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_int16(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public int GetInt32(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_int32(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public long GetInt64(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_int64(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public float GetFloat(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_float(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public double GetDouble(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_double(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        /// <summary>A Float16 cell; the conversion is exact.</summary>
        public float GetFloat16(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_float16(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        /// <summary>A Float8E4M3 or Float8E5M2 cell; the conversion is exact.</summary>
        public float GetFloat8(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_float8(Handle, col, out var v)) ThrowGetError(col);
            return v;
        }
        public string GetString(int col)
        {
            if (!NativeMethods.bcsv_row_try_get_string(Handle, col, out var p)) ThrowGetError(col);
            return NativeMethods.PtrToStringUtf8(p);
        }

        [DoesNotReturn]
        private static void ThrowGetError(int col)
        {
            var err = NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_last_error());
            throw new BcsvException($"Get at column {col} failed: {err}");
        }

        // ── Typed setters ──────────────────────────────────────────────
        public void SetBool(int col, bool value)     => NativeMethods.bcsv_row_set_bool(WritableHandle, col, value);
        public void SetUInt8(int col, byte value)    => NativeMethods.bcsv_row_set_uint8(WritableHandle, col, value);
        public void SetUInt16(int col, ushort value) => NativeMethods.bcsv_row_set_uint16(WritableHandle, col, value);
        public void SetUInt32(int col, uint value)   => NativeMethods.bcsv_row_set_uint32(WritableHandle, col, value);
        public void SetUInt64(int col, ulong value)  => NativeMethods.bcsv_row_set_uint64(WritableHandle, col, value);
        public void SetInt8(int col, sbyte value)    => NativeMethods.bcsv_row_set_int8(WritableHandle, col, value);
        public void SetInt16(int col, short value)   => NativeMethods.bcsv_row_set_int16(WritableHandle, col, value);
        public void SetInt32(int col, int value)     => NativeMethods.bcsv_row_set_int32(WritableHandle, col, value);
        public void SetInt64(int col, long value)    => NativeMethods.bcsv_row_set_int64(WritableHandle, col, value);
        public void SetFloat(int col, float value)   => NativeMethods.bcsv_row_set_float(WritableHandle, col, value);
        public void SetDouble(int col, double value) => NativeMethods.bcsv_row_set_double(WritableHandle, col, value);
        /// <summary>Stores the nearest Float16, ties to even; a value that is too large becomes infinity.</summary>
        public void SetFloat16(int col, float value) => NativeMethods.bcsv_row_set_float16(WritableHandle, col, value);
        /// <summary>
        /// Stores the nearest value of a Float8E4M3 or Float8E5M2 column, ties to even. A value that is
        /// too large becomes infinity, or NaN in Float8E4M3, which has no infinity.
        /// </summary>
        public void SetFloat8(int col, float value)  => NativeMethods.bcsv_row_set_float8(WritableHandle, col, value);
        public void SetString(int col, string value) => NativeMethods.bcsv_row_set_string(WritableHandle, col, value);

        // ── Generic get/set ────────────────────────────────────────────
        public T Get<T>(int col)
        {
            if (typeof(T) == typeof(bool))   return (T)(object)GetBool(col);
            if (typeof(T) == typeof(byte))   return (T)(object)GetUInt8(col);
            if (typeof(T) == typeof(ushort)) return (T)(object)GetUInt16(col);
            if (typeof(T) == typeof(uint))   return (T)(object)GetUInt32(col);
            if (typeof(T) == typeof(ulong))  return (T)(object)GetUInt64(col);
            if (typeof(T) == typeof(sbyte))  return (T)(object)GetInt8(col);
            if (typeof(T) == typeof(short))  return (T)(object)GetInt16(col);
            if (typeof(T) == typeof(int))    return (T)(object)GetInt32(col);
            if (typeof(T) == typeof(long))   return (T)(object)GetInt64(col);
            if (typeof(T) == typeof(float))  return (T)(object)GetFloat(col);
            if (typeof(T) == typeof(double)) return (T)(object)GetDouble(col);
            if (typeof(T) == typeof(string)) return (T)(object)GetString(col);
            throw new BcsvException($"Unsupported type: {typeof(T)}");
        }

        public void Set<T>(int col, T value)
        {
            switch (value)
            {
                case bool v:   SetBool(col, v); break;
                case byte v:   SetUInt8(col, v); break;
                case ushort v: SetUInt16(col, v); break;
                case uint v:   SetUInt32(col, v); break;
                case ulong v:  SetUInt64(col, v); break;
                case sbyte v:  SetInt8(col, v); break;
                case short v:  SetInt16(col, v); break;
                case int v:    SetInt32(col, v); break;
                case long v:   SetInt64(col, v); break;
                case float v:  SetFloat(col, v); break;
                case double v: SetDouble(col, v); break;
                case string v: SetString(col, v); break;
                default: throw new BcsvException($"Unsupported type: {typeof(T)}");
            }
        }

        // ── Array access (Span-based, zero-copy via IL2CPP) ────────────
        public unsafe void GetBools(int startCol, Span<bool> dst)
        {
            fixed (bool* p = dst)
                NativeMethods.bcsv_row_get_bool_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetBools(int startCol, ReadOnlySpan<bool> src)
        {
            fixed (bool* p = src)
                NativeMethods.bcsv_row_set_bool_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetUInt8s(int startCol, Span<byte> dst)
        {
            fixed (byte* p = dst)
                NativeMethods.bcsv_row_get_uint8_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetUInt8s(int startCol, ReadOnlySpan<byte> src)
        {
            fixed (byte* p = src)
                NativeMethods.bcsv_row_set_uint8_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetUInt16s(int startCol, Span<ushort> dst)
        {
            fixed (ushort* p = dst)
                NativeMethods.bcsv_row_get_uint16_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetUInt16s(int startCol, ReadOnlySpan<ushort> src)
        {
            fixed (ushort* p = src)
                NativeMethods.bcsv_row_set_uint16_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetUInt32s(int startCol, Span<uint> dst)
        {
            fixed (uint* p = dst)
                NativeMethods.bcsv_row_get_uint32_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetUInt32s(int startCol, ReadOnlySpan<uint> src)
        {
            fixed (uint* p = src)
                NativeMethods.bcsv_row_set_uint32_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetUInt64s(int startCol, Span<ulong> dst)
        {
            fixed (ulong* p = dst)
                NativeMethods.bcsv_row_get_uint64_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetUInt64s(int startCol, ReadOnlySpan<ulong> src)
        {
            fixed (ulong* p = src)
                NativeMethods.bcsv_row_set_uint64_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetInt8s(int startCol, Span<sbyte> dst)
        {
            fixed (sbyte* p = dst)
                NativeMethods.bcsv_row_get_int8_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetInt8s(int startCol, ReadOnlySpan<sbyte> src)
        {
            fixed (sbyte* p = src)
                NativeMethods.bcsv_row_set_int8_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetInt16s(int startCol, Span<short> dst)
        {
            fixed (short* p = dst)
                NativeMethods.bcsv_row_get_int16_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetInt16s(int startCol, ReadOnlySpan<short> src)
        {
            fixed (short* p = src)
                NativeMethods.bcsv_row_set_int16_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetInt32s(int startCol, Span<int> dst)
        {
            fixed (int* p = dst)
                NativeMethods.bcsv_row_get_int32_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetInt32s(int startCol, ReadOnlySpan<int> src)
        {
            fixed (int* p = src)
                NativeMethods.bcsv_row_set_int32_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetInt64s(int startCol, Span<long> dst)
        {
            fixed (long* p = dst)
                NativeMethods.bcsv_row_get_int64_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetInt64s(int startCol, ReadOnlySpan<long> src)
        {
            fixed (long* p = src)
                NativeMethods.bcsv_row_set_int64_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetFloats(int startCol, Span<float> dst)
        {
            fixed (float* p = dst)
                NativeMethods.bcsv_row_get_float_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetFloats(int startCol, ReadOnlySpan<float> src)
        {
            fixed (float* p = src)
                NativeMethods.bcsv_row_set_float_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public unsafe void GetDoubles(int startCol, Span<double> dst)
        {
            fixed (double* p = dst)
                NativeMethods.bcsv_row_get_double_array(Handle, startCol, (IntPtr)p, (nuint)dst.Length);
        }

        public unsafe void SetDoubles(int startCol, ReadOnlySpan<double> src)
        {
            fixed (double* p = src)
                NativeMethods.bcsv_row_set_double_array(WritableHandle, startCol, (IntPtr)p, (nuint)src.Length);
        }

        public void Clear() => NativeMethods.bcsv_row_clear(WritableHandle);

        public override string ToString()
            => NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_row_to_string(Handle));
    }
}