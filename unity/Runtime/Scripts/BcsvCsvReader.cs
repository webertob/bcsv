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
        private string _readFailure;   // why reading ended early; null: it did not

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
            var error = OpenFile(filename, hasHeader);
            if (error != null) throw new BcsvException($"Failed to open CSV: {error}");
        }

        /// <summary>Tries to open a CSV file. Returns false on failure (no exception).</summary>
        public bool TryOpen(string filename, bool hasHeader = true) =>
            OpenFile(filename, hasHeader) == null;

        /// <summary>Null on success, else the native reason.</summary>
        private string OpenFile(string filename, bool hasHeader)
        {
            if (!NativeMethods.bcsv_csv_reader_open(_handle, filename, hasHeader))
            {
                var reason = NativeMethods.LastError();
                // Unless refused because a file is open: reading now fails for this reason.
                if (!IsOpen) _readFailure = reason;
                return reason;
            }
            _readFailure = null;
            _row = new BcsvRow(NativeMethods.bcsv_csv_reader_row(_handle), Lease);
            return null;
        }

        public void Close()
        {
            NativeMethods.bcsv_csv_reader_close(_handle);
            _readFailure = null;
        }

        public bool IsOpen => NativeMethods.bcsv_csv_reader_is_open(_handle);

        /// <summary>
        /// Advance to next row. Returns false at the end of the data only. A line with
        /// the wrong number of cells is skipped, and a cell that does not parse gives the
        /// default value; neither throws.
        /// </summary>
        /// <exception cref="BcsvException">
        /// A record cannot be read; the message is the native error text. Every further
        /// call throws the same error until <see cref="Close"/> or the next successful open.
        /// </exception>
        public bool ReadNext()
        {
            if (_readFailure == null)
            {
                if (NativeMethods.bcsv_csv_reader_next(_handle)) return true;
                var error = NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_last_error());
                // At the end the native channel still holds the last warning about a
                // skipped line or a defaulted cell, and on a closed reader the text of
                // an older call; neither is a failed read.
                if (error.Length == 0 || error.StartsWith("Warning:", StringComparison.Ordinal)
                    || (_handle != 0 && !IsOpen))
                    return false;
                _readFailure = error;
            }
            throw new BcsvException(_readFailure);
        }
        public BcsvRow Row => _row;
        public long CurrentIndex => (long)NativeMethods.bcsv_csv_reader_index(_handle);

        /// <summary>
        /// Since the file was opened: cells that did not fit their column (read as 0 or false),
        /// and lines skipped for their number of cells.
        /// </summary>
        public long ParseErrorCount => (long)NativeMethods.bcsv_csv_reader_parse_error_count(_handle);

        public IEnumerator<BcsvRow> GetEnumerator()
        {
            while (ReadNext())
                yield return _row;
        }

        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}
