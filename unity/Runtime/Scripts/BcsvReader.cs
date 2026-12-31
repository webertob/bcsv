// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Threading;

namespace BCSV
{
    /// <summary>
    /// Reads rows sequentially from a BCSV binary file. Supports IEnumerable for
    /// foreach iteration. Also supports random access via Read(index).
    /// </summary>
    public sealed class BcsvReader : IDisposable, IEnumerable<BcsvRow>
    {
        private nint _handle;
        private int _disposed;   // Interlocked claim flag: 0 = live
        private BcsvLayout _layout;
        private BcsvRow _row;
        private string _error;   // why the last failed call failed; null: ask the handle
        private string _readFailure;   // why sequential reading ended early; null: it did not

        public BcsvReader()
        {
            _handle = NativeMethods.bcsv_reader_create();
            if (_handle == 0)
                throw new BcsvException("Failed to create reader");
        }

        ~BcsvReader() => Dispose(false);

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
            _layout = null;          // borrowed from the handle that dies here
            if (handle != 0)
                NativeMethods.bcsv_reader_destroy(handle);
        }

        /// <summary>
        /// Opens a file. Throws BcsvException on failure.
        /// A file without a footer (stream mode, or its writer never reached Close())
        /// is read once to count its complete rows; that is no error.
        /// </summary>
        public void Open(string filename)
        {
            if (!TryOpen(filename))
                throw new BcsvException($"Failed to open: {_error}");
        }

        /// <summary>Opens a file with optional footer rebuild. Throws on failure.</summary>
        public void Open(string filename, bool rebuildFooter)
        {
            if (!TryOpen(filename, rebuildFooter))
                throw new BcsvException($"Failed to open: {_error}");
        }

        /// <summary>
        /// Tries to open a file. Returns false on failure (no exception);
        /// <see cref="ErrorMessage"/> then says why.
        /// </summary>
        public bool TryOpen(string filename) =>
            Opened(NativeMethods.bcsv_reader_open(_handle, filename));

        /// <summary>
        /// Tries to open with optional footer rebuild. Returns false on failure;
        /// <see cref="ErrorMessage"/> then says why.
        /// </summary>
        public bool TryOpen(string filename, bool rebuildFooter) =>
            Opened(NativeMethods.bcsv_reader_open_ex(_handle, filename, rebuildFooter));

        /// <summary>Takes over the result of a native open made just before.</summary>
        private bool Opened(bool ok)
        {
            if (!ok)
            {
                _error = NativeMethods.LastError();
                // Unless refused because a file is open: reading now fails for this reason.
                if (!IsOpen) _readFailure = _error;
                return false;
            }
            _error = null;
            _readFailure = null;
            _row = new BcsvRow(NativeMethods.bcsv_reader_row(_handle), Lease);
            // Now, not on first use: the native library hands the layout out only
            // while the file is open, and Layout stays readable after Close().
            _layout = new BcsvLayout(NativeMethods.bcsv_reader_layout(_handle), ownsHandle: false, this, Lease);
            return true;
        }

        public void Close()
        {
            NativeMethods.bcsv_reader_close(_handle);
            _readFailure = null;
        }
        public bool IsOpen => NativeMethods.bcsv_reader_is_open(_handle);

        public string Filename
        {
            get
            {
                var ptr = NativeMethods.bcsv_reader_filename(_handle);
                return ptr == IntPtr.Zero ? null : NativeMethods.PtrToStringAuto(ptr);
            }
        }

        /// <summary>
        /// Advance to next row. Returns false at the end of the data only.
        /// </summary>
        /// <exception cref="BcsvException">
        /// A row or packet cannot be read; the message is the native error text. What was
        /// copied out of earlier rows stays valid, the content of <see cref="Row"/> does
        /// not. Sequential reading of this file is over: every further call throws the
        /// same error until <see cref="Close"/> or the next successful open.
        /// </exception>
        public bool ReadNext()
        {
            ThrowIfReadFailed();
            if (NativeMethods.bcsv_reader_next(_handle)) return true;
            // Not from the handle: it does not know about a row that could not be decoded.
            var error = NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_last_error());
            // A closed reader has no rows; the text then belongs to an older call.
            if (error.Length != 0 && (_handle == 0 || IsOpen)) throw ReadFailed(error);
            _error = string.Empty;
            return false;
        }

        // Rows are missing after a failed one. The native reader would go on with the next
        // packet; here one failure ends the reading, also for a sampler and after a failed open.
        internal void ThrowIfReadFailed()
        {
            if (_readFailure != null) throw ReadFailed(_readFailure);
        }

        internal BcsvException ReadFailed(string reason)
        {
            _readFailure = reason;
            _error = reason;
            return new BcsvException(reason);
        }

        /// <summary>
        /// Random access: read row at given index. Returns false if that fails;
        /// <see cref="ErrorMessage"/> then says why.
        /// </summary>
        public bool Read(long index)
        {
            if (NativeMethods.bcsv_reader_read(_handle, (nuint)index)) return true;
            _error = NativeMethods.LastError();
            return false;
        }

        /// <summary>
        /// Current row (reference — data changes on ReadNext/Read). It is read-only, because
        /// the next row reuses the cells that did not change.
        /// </summary>
        public BcsvRow Row => _row;

        /// <summary>
        /// The columns of the open file. Stays readable after <see cref="Close"/>, until
        /// the reader is disposed or opens another file. Before the first successful
        /// open it has no columns. While the file is open it cannot be changed: change a
        /// <see cref="BcsvLayout.Clone"/>.
        /// </summary>
        public BcsvLayout Layout => _layout ?? new BcsvLayout(0, ownsHandle: false);

        public long RowCount => (long)NativeMethods.bcsv_reader_count_rows(_handle);
        public long CurrentIndex => (long)NativeMethods.bcsv_reader_index(_handle);
        public byte CompressionLevel => NativeMethods.bcsv_reader_compression_level(_handle);
        public FileFlags FileFlags => (FileFlags)NativeMethods.bcsv_reader_file_flags(_handle);

        /// <summary>
        /// False for stream-mode files, for interrupted files (the writer never reached Close(),
        /// so rows can be missing at the end) and if the footer is damaged.
        /// </summary>
        public bool HasFooter => NativeMethods.bcsv_reader_has_footer(_handle);

        /// <summary>When the file was written, in seconds since 1970; 0 = unknown.</summary>
        public long CreationTime => (long)NativeMethods.bcsv_reader_creation_time(_handle);

        /// <summary>
        /// The user's pairs of header and footer, without the reserved "bcsv." keys. Like the two
        /// below, a new copy on each call, and empty if there is none or no file is open.
        /// </summary>
        public BcsvMetadata Metadata =>
            BcsvMetadata.Take(NativeMethods.bcsv_reader_copy_metadata(_handle), "Metadata");

        /// <summary>All pairs of the header, with column attributes and provenance.</summary>
        public BcsvMetadata HeaderMetadata =>
            BcsvMetadata.Take(NativeMethods.bcsv_reader_copy_header_metadata(_handle), "HeaderMetadata");

        /// <summary>All pairs of the footer; empty without a valid one.</summary>
        public BcsvMetadata FooterMetadata =>
            BcsvMetadata.Take(NativeMethods.bcsv_reader_copy_footer_metadata(_handle), "FooterMetadata");

        /// <summary>
        /// Why the last open or read that returned false or threw did so; empty if that
        /// was the end of the file.
        /// </summary>
        public string ErrorMessage =>
            _error ?? NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_reader_error_msg(_handle));

        internal nint Handle => _handle;

        /// <summary>
        /// Read up to maxRows rows from current position into column-oriented buffers.
        /// Returns a ColumnData with the actual number of rows read.
        /// Returns null at EOF (0 rows available).
        /// </summary>
        /// <exception cref="BcsvException">
        /// A row or packet cannot be read. No row of that batch is returned, and
        /// sequential reading is over as described at <see cref="ReadNext"/>.
        /// </exception>
        public ColumnData ReadBatch(int maxRows)
        {
            if (maxRows <= 0)
                throw new ArgumentOutOfRangeException(nameof(maxRows), maxRows, "Must be positive");

            ThrowIfReadFailed();
            // A closed reader has no rows; an error text would belong to an older call.
            if (_handle != 0 && !IsOpen) return null;
            ColumnData result;
            try
            {
                result = BcsvColumns.ReadColumnsFromHandle(_handle, Layout, maxRows);
            }
            catch (BcsvException ex)
            {
                throw ReadFailed(ex.Message);
            }
            if (result.RowCount == 0) { result.Dispose(); return null; }
            return result;
        }

        // ── IEnumerable<BcsvRow> — enables foreach ─────────────────────
        public IEnumerator<BcsvRow> GetEnumerator()
        {
            while (ReadNext())
                yield return _row;
        }

        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();
    }
}