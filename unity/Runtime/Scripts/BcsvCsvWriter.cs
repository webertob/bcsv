// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Threading;

namespace BCSV
{
    /// <summary>Writes rows to a CSV text file from typed BCSV rows.</summary>
    public sealed class BcsvCsvWriter : IDisposable
    {
        private nint _handle;
        private int _disposed;   // Interlocked claim flag: 0 = live
        private BcsvRow _row;

        public BcsvCsvWriter(BcsvLayout layout, char delimiter = ',', char decimalSep = '.')
        {
            _handle = NativeMethods.bcsv_csv_writer_create(layout.Handle,
                (byte)delimiter, (byte)decimalSep);
            if (_handle == 0)
                throw new BcsvException("Failed to create CSV writer");
        }

        ~BcsvCsvWriter() => Dispose(false);

        private NativeLease _lease;   // taken on the first loan of a row or layout
        internal NativeLease Lease => _lease.IsNone ? _lease = NativeLease.Open(this) : _lease;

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
            {
                // Close before destroy: a CSV writer torn down by the finalizer
                // still flushes and closes its file deterministically.
                NativeMethods.bcsv_csv_writer_close(handle);
                NativeMethods.bcsv_csv_writer_destroy(handle);
            }
        }

        /// <summary>Opens a CSV file for writing. Throws BcsvException on failure.</summary>
        public void Open(string filename, bool overwrite = false, bool includeHeader = true)
        {
            if (!NativeMethods.bcsv_csv_writer_open(_handle, filename, overwrite, includeHeader))
                NativeMethods.ThrowLastError("Failed to open CSV writer");
            _row = new BcsvRow(NativeMethods.bcsv_csv_writer_row(_handle), Lease);
        }

        /// <summary>Tries to open a CSV file for writing. Returns false on failure.</summary>
        public bool TryOpen(string filename, bool overwrite = false, bool includeHeader = true)
        {
            if (!NativeMethods.bcsv_csv_writer_open(_handle, filename, overwrite, includeHeader))
                return false;
            _row = new BcsvRow(NativeMethods.bcsv_csv_writer_row(_handle), Lease);
            return true;
        }

        /// <summary>
        /// Flushes and closes the file. Does nothing when no file is open. Throws
        /// <see cref="BcsvException"/> when the native library reports a failure;
        /// <see cref="Dispose()"/> closes too, but silently.
        /// </summary>
        public void Close()
        {
            if (_handle == 0) return;
            NativeMethods.bcsv_csv_writer_close(_handle);
            var error = NativeMethods.CloseError();
            if (error != null)
                throw new BcsvException($"CSV Close failed: {error}");
        }

        public bool IsOpen => NativeMethods.bcsv_csv_writer_is_open(_handle);

        public BcsvRow Row => _row;

        /// <summary>Writes the current internal row to file.</summary>
        public void WriteRow()
        {
            if (!NativeMethods.bcsv_csv_writer_next(_handle))
                NativeMethods.ThrowLastError("CSV WriteRow failed");
        }

        /// <summary>Writes an external row to file.</summary>
        public void Write(BcsvRow row)
        {
            var lender = row.Borrow(out var source);
            bool ok = NativeMethods.bcsv_csv_writer_write(_handle, source);
            GC.KeepAlive(lender);
            if (!ok)
                NativeMethods.ThrowLastError("CSV Write failed");
        }

        public long RowCount => (long)NativeMethods.bcsv_csv_writer_index(_handle);
    }
}
