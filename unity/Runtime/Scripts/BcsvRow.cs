// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;
using System.Threading;

namespace BCSV
{
    /// <summary>
    /// Whether the wrapper that lent a row or layout still has its native memory. A
    /// lender takes a slot of a static table on its first loan and gives it up in
    /// Dispose(), which its finalizer runs too. A borrower keeps two numbers, so that
    /// BcsvRow stays an unmanaged struct, and asks before each native call.
    /// </summary>
    internal readonly struct NativeLease
    {
        // The slot's weak handle is allocated once, reused and never freed.
        private sealed class Slot
        {
            internal long Id;   // of the current lease; 0: free
            internal GCHandle Lender = GCHandle.Alloc(null, GCHandleType.Weak);
        }

        private static readonly object Gate = new object();
        private static readonly Stack<int> FreeSlots = new Stack<int>();
        private static Slot[] _slots = new Slot[0];   // grows by copy; read without the lock
        private static int _used;
        private static long _lastId;

        private readonly long _id;   // never reused; 0: no lender
        private readonly int _slot;

        private NativeLease(long id, int slot)
        {
            _id = id;
            _slot = slot;
        }

        internal bool IsNone => _id == 0;

        internal static NativeLease Open(object lender)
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
                    if (slot == _slots.Length)
                    {
                        var grown = new Slot[slot * 2 + 16];
                        Array.Copy(_slots, grown, slot);
                        Volatile.Write(ref _slots, grown);
                    }
                    Volatile.Write(ref _slots[slot], new Slot());
                }
                var entry = _slots[slot];
                long id = ++_lastId;
                entry.Lender.Target = lender;
                Volatile.Write(ref entry.Id, id);
                return new NativeLease(id, slot);
            }
        }

        internal void Close()
        {
            if (_id == 0) return;
            lock (Gate)
            {
                var entry = _slots[_slot];
                if (entry.Id != _id) return;   // closed before
                Volatile.Write(ref entry.Id, 0);
                entry.Lender.Target = null;
                FreeSlots.Push(_slot);
            }
        }

        /// <summary>
        /// The lender, or null if there is none. Pass it to GC.KeepAlive after the
        /// native call: until then it can not be finalized. Throws once the lender is
        /// disposed or collected.
        /// </summary>
        internal object Borrow()
        {
            if (_id == 0) return null;
            var entry = Volatile.Read(ref Volatile.Read(ref _slots)[_slot]);
            var lender = entry.Lender.Target;   // before the id: then it is this lease's
            if (lender != null && Volatile.Read(ref entry.Id) == _id) return lender;
            throw new ObjectDisposedException(null,
                "The reader, writer or sampler this was borrowed from has been disposed.");
        }
    }

    /// <summary>
    /// Provides typed get/set access to a single BCSV row.
    /// Non-owning wrapper — always references the internal row of a reader, writer or
    /// sampler. It does not keep that object alive: using the row after its owner was
    /// disposed or collected throws ObjectDisposedException.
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

        /// <summary>
        /// The native row for one call. Throws if its owner is gone. Pass the result to
        /// GC.KeepAlive after the call.
        /// </summary>
        internal object Borrow(out nint row)
        {
            row = _handle;
            return _lease.Borrow();
        }

        /// <summary>For comparing only, never for a native call.</summary>
        internal nint RawHandle => _handle;

        public int ColumnCount
        {
            get
            {
                var lender = Borrow(out var row);
                int count = (int)NativeMethods.bcsv_row_column_count(row);
                GC.KeepAlive(lender);
                return count;
            }
        }

        // ── Typed getters ──────────────────────────────────────────────
        // Strict type checks at native speed (ADR-0006): a wrong-type column
        // throws BcsvException instead of silently returning 0/false/null as
        // versions up to 1.5.19 did. GetDouble additionally widens every type
        // that converts losslessly (bool, all int/uint up to 32 bit, float);
        // int64/uint64/string columns stay an error. Success path is one
        // P/Invoke call — the error channel is consulted only when the native
        // layer rejects the request.
        public bool GetBool(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_bool(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public byte GetUInt8(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_uint8(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public ushort GetUInt16(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_uint16(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public uint GetUInt32(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_uint32(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public ulong GetUInt64(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_uint64(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public sbyte GetInt8(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_int8(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public short GetInt16(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_int16(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public int GetInt32(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_int32(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public long GetInt64(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_int64(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public float GetFloat(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_float(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public double GetDouble(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_double(row, col, out var v);
            GC.KeepAlive(lender);
            if (!ok) ThrowGetError(col);
            return v;
        }
        public string GetString(int col)
        {
            var lender = Borrow(out var row);
            bool ok = NativeMethods.bcsv_row_try_get_string(row, col, out var p);
            if (!ok) ThrowGetError(col);
            string text = NativeMethods.PtrToStringUtf8(p);
            GC.KeepAlive(lender);
            return text;
        }

        [DoesNotReturn]
        private static void ThrowGetError(int col)
        {
            var err = NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_last_error());
            throw new BcsvException($"Get at column {col} failed: {err}");
        }

        // ── Typed setters ──────────────────────────────────────────────
        public void SetBool(int col, bool value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_bool(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetUInt8(int col, byte value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_uint8(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetUInt16(int col, ushort value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_uint16(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetUInt32(int col, uint value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_uint32(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetUInt64(int col, ulong value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_uint64(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetInt8(int col, sbyte value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_int8(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetInt16(int col, short value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_int16(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetInt32(int col, int value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_int32(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetInt64(int col, long value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_int64(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetFloat(int col, float value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_float(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetDouble(int col, double value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_double(row, col, value);
            GC.KeepAlive(lender);
        }
        public void SetString(int col, string value)
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_set_string(row, col, value);
            GC.KeepAlive(lender);
        }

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
            var lender = Borrow(out var row);
            fixed (bool* p = dst)
                NativeMethods.bcsv_row_get_bool_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetBools(int startCol, ReadOnlySpan<bool> src)
        {
            var lender = Borrow(out var row);
            fixed (bool* p = src)
                NativeMethods.bcsv_row_set_bool_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetUInt8s(int startCol, Span<byte> dst)
        {
            var lender = Borrow(out var row);
            fixed (byte* p = dst)
                NativeMethods.bcsv_row_get_uint8_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetUInt8s(int startCol, ReadOnlySpan<byte> src)
        {
            var lender = Borrow(out var row);
            fixed (byte* p = src)
                NativeMethods.bcsv_row_set_uint8_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetUInt16s(int startCol, Span<ushort> dst)
        {
            var lender = Borrow(out var row);
            fixed (ushort* p = dst)
                NativeMethods.bcsv_row_get_uint16_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetUInt16s(int startCol, ReadOnlySpan<ushort> src)
        {
            var lender = Borrow(out var row);
            fixed (ushort* p = src)
                NativeMethods.bcsv_row_set_uint16_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetUInt32s(int startCol, Span<uint> dst)
        {
            var lender = Borrow(out var row);
            fixed (uint* p = dst)
                NativeMethods.bcsv_row_get_uint32_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetUInt32s(int startCol, ReadOnlySpan<uint> src)
        {
            var lender = Borrow(out var row);
            fixed (uint* p = src)
                NativeMethods.bcsv_row_set_uint32_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetUInt64s(int startCol, Span<ulong> dst)
        {
            var lender = Borrow(out var row);
            fixed (ulong* p = dst)
                NativeMethods.bcsv_row_get_uint64_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetUInt64s(int startCol, ReadOnlySpan<ulong> src)
        {
            var lender = Borrow(out var row);
            fixed (ulong* p = src)
                NativeMethods.bcsv_row_set_uint64_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetInt8s(int startCol, Span<sbyte> dst)
        {
            var lender = Borrow(out var row);
            fixed (sbyte* p = dst)
                NativeMethods.bcsv_row_get_int8_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetInt8s(int startCol, ReadOnlySpan<sbyte> src)
        {
            var lender = Borrow(out var row);
            fixed (sbyte* p = src)
                NativeMethods.bcsv_row_set_int8_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetInt16s(int startCol, Span<short> dst)
        {
            var lender = Borrow(out var row);
            fixed (short* p = dst)
                NativeMethods.bcsv_row_get_int16_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetInt16s(int startCol, ReadOnlySpan<short> src)
        {
            var lender = Borrow(out var row);
            fixed (short* p = src)
                NativeMethods.bcsv_row_set_int16_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetInt32s(int startCol, Span<int> dst)
        {
            var lender = Borrow(out var row);
            fixed (int* p = dst)
                NativeMethods.bcsv_row_get_int32_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetInt32s(int startCol, ReadOnlySpan<int> src)
        {
            var lender = Borrow(out var row);
            fixed (int* p = src)
                NativeMethods.bcsv_row_set_int32_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetInt64s(int startCol, Span<long> dst)
        {
            var lender = Borrow(out var row);
            fixed (long* p = dst)
                NativeMethods.bcsv_row_get_int64_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetInt64s(int startCol, ReadOnlySpan<long> src)
        {
            var lender = Borrow(out var row);
            fixed (long* p = src)
                NativeMethods.bcsv_row_set_int64_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetFloats(int startCol, Span<float> dst)
        {
            var lender = Borrow(out var row);
            fixed (float* p = dst)
                NativeMethods.bcsv_row_get_float_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetFloats(int startCol, ReadOnlySpan<float> src)
        {
            var lender = Borrow(out var row);
            fixed (float* p = src)
                NativeMethods.bcsv_row_set_float_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void GetDoubles(int startCol, Span<double> dst)
        {
            var lender = Borrow(out var row);
            fixed (double* p = dst)
                NativeMethods.bcsv_row_get_double_array(row, startCol, (IntPtr)p, (nuint)dst.Length);
            GC.KeepAlive(lender);
        }

        public unsafe void SetDoubles(int startCol, ReadOnlySpan<double> src)
        {
            var lender = Borrow(out var row);
            fixed (double* p = src)
                NativeMethods.bcsv_row_set_double_array(row, startCol, (IntPtr)p, (nuint)src.Length);
            GC.KeepAlive(lender);
        }

        public void Clear()
        {
            var lender = Borrow(out var row);
            NativeMethods.bcsv_row_clear(row);
            GC.KeepAlive(lender);
        }

        public override string ToString()
        {
            var lender = Borrow(out var row);
            string text = NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_row_to_string(row));
            GC.KeepAlive(lender);
            return text;
        }
    }
}