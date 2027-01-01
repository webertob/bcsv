// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Threading;

namespace BCSV
{
    /// <summary>
    /// Expression-based filter and projection over a BcsvReader.
    /// Wraps the native bcsv_sampler_t handle.
    /// </summary>
    public sealed class BcsvSampler : IDisposable, IEnumerable<BcsvRow>
    {
        private nint _handle;
        private int _disposed;   // Interlocked claim flag: 0 = live
        private readonly BcsvReader _reader;   // keep-alive: sampler borrows its reader
        private BcsvLayout _outputLayout;
        private BcsvRow _row;

        /// <param name="reader">An opened reader. Kept alive while the sampler lives.</param>
        public BcsvSampler(BcsvReader reader)
        {
            _handle = NativeMethods.bcsv_sampler_create(reader.Handle);
            if (_handle == 0)
                throw new BcsvException("Failed to create sampler");
            // The native sampler references the reader throughout its life.
            // Holding the managed wrapper here keeps a finalizer-reclaimed reader
            // from destroying its handle under the sampler's feet (finalizer order).
            _reader = reader;
        }

        ~BcsvSampler() => Dispose(false);

        private NativeLease _lease;      // taken on the first loan of a layout
        private NativeLease _rowLease;   // of a row: a new expression ends it
        internal NativeLease Lease => _lease.IsNone ? _lease = NativeLease.Open() : _lease;
        private NativeLease RowLease => _rowLease.IsNone ? _rowLease = NativeLease.Open() : _rowLease;

        // A new expression can free the native row, also one that does not compile.
        private void EndRow()
        {
            _rowLease.Close();
            _rowLease = default;
            _row = default;
        }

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
            _rowLease.Close();
            var handle = _handle;
            _handle = 0;
            _outputLayout = null;    // borrowed from the handle that dies here
            if (handle != 0)
                NativeMethods.bcsv_sampler_destroy(handle);
        }

        /// <summary>The reader this sampler was created over.</summary>
        public BcsvReader Reader => _reader;

        // The native sampler reads through a reference to the native reader, which
        // Dispose() of the reader destroys.
        private void ThrowIfReaderDisposed()
        {
            if (_reader.Handle == 0) throw new ObjectDisposedException(nameof(BcsvReader));
        }

        public void SetConditional(string expr)
        {
            ThrowIfReaderDisposed();
            EndRow();
            if (!NativeMethods.bcsv_sampler_set_conditional(_handle, expr))
                NativeMethods.ThrowLastError("Conditional compile failed");
        }

        public void SetSelection(string expr)
        {
            ThrowIfReaderDisposed();
            EndRow();
            if (!NativeMethods.bcsv_sampler_set_selection(_handle, expr))
                NativeMethods.ThrowLastError("Selection compile failed");
        }

        public SamplerMode Mode
        {
            get => NativeMethods.bcsv_sampler_get_mode(_handle);
            set => NativeMethods.bcsv_sampler_set_mode(_handle, value);
        }

        /// <summary>Advance to next matching row. Returns false when done.</summary>
        /// <exception cref="BcsvException">
        /// A row cannot be read or an expression cannot be evaluated on it; the message
        /// is the native error text. It counts as a failed read of <see cref="Reader"/>,
        /// see <see cref="BcsvReader.ReadNext"/>.
        /// </exception>
        public bool Next()
        {
            ThrowIfReaderDisposed();
            _reader.ThrowIfReadFailed();
            if (NativeMethods.bcsv_sampler_next(_handle))
            {
                // Without a selection the native row is the reader's own, and lives as
                // long as the reader does; otherwise it is the sampler's.
                nint row = NativeMethods.bcsv_sampler_row(_handle);
                _row = row == _reader.Row.RawHandle ? _reader.Row : new BcsvRow(row, RowLease);
                return true;
            }
            var error = NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_last_error());
            if (error.Length == 0) return false;
            // A disposed sampler has read nothing: its reader is as good as before.
            if (_handle == 0) throw new BcsvException(error);
            throw _reader.ReadFailed(error);
        }

        /// <summary>Current output row (valid after Next() returns true, until an expression is set).</summary>
        public BcsvRow Row => _row;

        /// <summary>The columns <see cref="Row"/> has. Empty once disposed.</summary>
        public BcsvLayout OutputLayout
        {
            get
            {
                // A disposed sampler has no layout to borrow; never keep that answer.
                if (_outputLayout == null && _handle != 0)
                    _outputLayout = new BcsvLayout(
                        NativeMethods.bcsv_sampler_output_layout(_handle), ownsHandle: false, this, Lease);
                return _outputLayout ?? new BcsvLayout(0, ownsHandle: false);
            }
        }

        public long SourceRowPos => (long)NativeMethods.bcsv_sampler_source_row_pos(_handle);

        public IEnumerator<BcsvRow> GetEnumerator()
        {
            while (Next())
                yield return _row;
        }

        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}
