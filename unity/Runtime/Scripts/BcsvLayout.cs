// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Threading;

namespace BCSV
{
    /// <summary>
    /// Defines the column schema (names and types) for a BCSV file.
    /// Wraps the native bcsv_layout_t handle.
    /// </summary>
    public sealed class BcsvLayout : IDisposable, IReadOnlyList<ColumnDefinition>
    {
        private nint _handle;
        private readonly object _lender;   // of a borrowed handle; held so it is not finalized first
        private readonly NativeLease _lease;
        internal nint Handle
        {
            get
            {
                if (!_lease.IsCurrent) NativeLease.ThrowEnded();
                return _handle;
            }
        }
        private readonly bool _ownsHandle;
        private int _disposed;   // Interlocked claim flag: 0 = live

        public BcsvLayout()
        {
            _handle = NativeMethods.bcsv_layout_create();
            _ownsHandle = true;
            if (_handle == 0)
                throw new BcsvException("Failed to create layout");
        }

        internal BcsvLayout(nint handle, bool ownsHandle, object lender = null, NativeLease lease = default)
        {
            _handle = handle;
            _ownsHandle = ownsHandle;
            _lender = lender;
            _lease = lease;
        }

        ~BcsvLayout() => Dispose(false);

        public void Dispose()
        {
            Dispose(true);
            GC.SuppressFinalize(this);
        }

        private void Dispose(bool disposing)
        {
            // One-shot claim; see BcsvWriter.Dispose() for why. Borrowed
            // layouts (ownsHandle false, e.g. from a Reader) never destroy, and
            // their handle stays intact for the owning object.
            if (!_ownsHandle) return;
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            var handle = _handle;
            _handle = 0;
            if (handle != 0)
                NativeMethods.bcsv_layout_destroy(handle);
        }

        // The finalizer destroys an owned layout, and that of the owner the memory of a
        // borrowed one. Nothing else holds "this" while a native call uses Handle, so
        // every such call is followed by GC.KeepAlive(this), here for its result.
        private T Keep<T>(T result)
        {
            GC.KeepAlive(this);
            return result;
        }

        public int ColumnCount => Keep((int)NativeMethods.bcsv_layout_column_count(Handle));
        int IReadOnlyCollection<ColumnDefinition>.Count => ColumnCount;

        public ColumnDefinition this[int index]
        {
            get
            {
                var name = NativeMethods.PtrToStringUtf8(
                    NativeMethods.bcsv_layout_column_name(Handle, (nuint)index));
                var type = NativeMethods.bcsv_layout_column_type(Handle, (nuint)index);
                GC.KeepAlive(this);
                return new ColumnDefinition(name, type, index);
            }
        }

        public BcsvLayout AddColumn(string name, ColumnType type)
        {
            return AddColumn(ColumnCount, name, type);
        }

        public BcsvLayout AddColumn(int index, string name, ColumnType type)
        {
            if (!NativeMethods.bcsv_layout_add_column(Handle, (nuint)index, name, type))
                NativeMethods.ThrowLastError("AddColumn failed");
            GC.KeepAlive(this);
            return this;
        }

        public void RemoveColumn(int index)
        {
            NativeMethods.bcsv_layout_remove_column(Handle, (nuint)index);
            NativeMethods.ThrowIfError("RemoveColumn failed");
            GC.KeepAlive(this);
        }

        public void Clear()
        {
            NativeMethods.bcsv_layout_clear(Handle);
            NativeMethods.ThrowIfError("Clear failed");
            GC.KeepAlive(this);
        }

        public bool HasColumn(string name)
            => Keep(NativeMethods.bcsv_layout_has_column(Handle, name));

        public int ColumnIndex(string name)
            => Keep((int)NativeMethods.bcsv_layout_column_index(Handle, name));

        public string ColumnName(int index)
            => Keep(NativeMethods.PtrToStringUtf8(
                NativeMethods.bcsv_layout_column_name(Handle, (nuint)index)));

        public ColumnType ColumnType(int index)
            => Keep(NativeMethods.bcsv_layout_column_type(Handle, (nuint)index));

        // Keep old names as aliases for backward compat in samples
        public string GetColumnName(int index) => ColumnName(index);
        public ColumnType GetColumnType(int index) => ColumnType(index);
        public int GetColumnIndex(string name) => ColumnIndex(name);

        public void SetColumnName(int index, string name)
        {
            // The library locks the types of an open reader's columns, not their names.
            if (_lender is BcsvReader reader && reader.IsOpen)
                throw new BcsvException("SetColumnName failed: the layout of an open reader is read-only; change a Clone()");
            NativeMethods.bcsv_layout_set_column_name(Handle, (nuint)index, name);
            GC.KeepAlive(this);
        }

        public void SetColumnType(int index, ColumnType type)
        {
            NativeMethods.bcsv_layout_set_column_type(Handle, (nuint)index, type);
            NativeMethods.ThrowIfError("SetColumnType failed");
            GC.KeepAlive(this);
        }

        public bool IsCompatible(BcsvLayout other)
        {
            bool compatible = NativeMethods.bcsv_layout_is_compatible(Handle, other.Handle);
            GC.KeepAlive(other);
            return Keep(compatible);
        }

        public int ColumnCountByType(ColumnType type)
            => Keep((int)NativeMethods.bcsv_layout_column_count_by_type(Handle, type));

        public int RowDataSize
            => Keep((int)NativeMethods.bcsv_layout_row_data_size(Handle));

        public BcsvLayout Clone()
        {
            var h = Keep(NativeMethods.bcsv_layout_clone(Handle));
            return new BcsvLayout(h, ownsHandle: true);
        }

        public override string ToString()
            => Keep(NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_layout_to_string(Handle)));

        public IEnumerator<ColumnDefinition> GetEnumerator()
        {
            int count = ColumnCount;
            for (int i = 0; i < count; i++)
                yield return this[i];
        }

        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}