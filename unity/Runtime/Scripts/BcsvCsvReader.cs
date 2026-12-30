// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Threading;

namespace BCSV
{
    /// <summary>Reads rows from a CSV text file into typed BCSV rows.</summary>
    public sealed class BcsvCsvReader : IDisposable, IEnumerable<BcsvRow>
    {
        private nint _handle;
        private int _disposed;   // Interlocked claim flag: 0 = live
        private BcsvRow _row;

        public BcsvCsvReader(BcsvLayout layout, char delimiter = ',', char decimalSep = '.')
        {
            _handle = NativeMethods.bcsv_csv_reader_create(layout.Handle,
                (byte)delimiter, (byte)decimalSep);
            GC.KeepAlive(layout);   // a finalizer would destroy it under the call
            if (_handle == 0)
                throw new BcsvException("Failed to create CSV reader");
        }

        ~BcsvCsvReader() => Dispose(false);

        private NativeLease _lease;   // taken on the first loan of a row or layout
        internal NativeLease Lease => _lease.IsNone ? _lease = NativeLease.Open() : _lease;

        public void Dispose()
        {
            Dispose(true);
            GC.SuppressFinalize(this);
        }

        private void Dispose(bool disposing)
        {
            // One-shot claim; see BcsvWriter.Dispose() for why.
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            _lease.Close();   // before the memory it vouches for is gone
            var handle = _handle;
            _handle = 0;
            if (handle != 0)
                NativeMethods.bcsv_csv_reader_destroy(handle);
        }

        /// <summary>Opens a CSV file. Throws BcsvException on failure.</summary>
        public void Open(string filename, bool hasHeader = true)
        {
            if (!NativeMethods.bcsv_csv_reader_open(_handle, filename, hasHeader))
                NativeMethods.ThrowLastError("Failed to open CSV");
            _row = new BcsvRow(NativeMethods.bcsv_csv_reader_row(_handle), Lease);
        }

        /// <summary>Tries to open a CSV file. Returns false on failure (no exception).</summary>
        public bool TryOpen(string filename, bool hasHeader = true)
        {
            if (!NativeMethods.bcsv_csv_reader_open(_handle, filename, hasHeader))
                return false;
            _row = new BcsvRow(NativeMethods.bcsv_csv_reader_row(_handle), Lease);
            return true;
        }

        public void Close() => NativeMethods.bcsv_csv_reader_close(_handle);
        public bool IsOpen => NativeMethods.bcsv_csv_reader_is_open(_handle);

        public bool ReadNext() => NativeMethods.bcsv_csv_reader_next(_handle);
        public BcsvRow Row => _row;
        public long CurrentIndex => (long)NativeMethods.bcsv_csv_reader_index(_handle);

        public IEnumerator<BcsvRow> GetEnumerator()
        {
            while (ReadNext())
                yield return _row;
        }

        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}
