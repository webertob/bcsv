// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.

using System;
using System.Threading;

namespace BCSV
{
    /// <summary>
    /// Writes rows to a BCSV binary file. Wraps the native bcsv_writer_t handle.
    /// Use the Row property to fill data, then call WriteRow() to commit.
    /// </summary>
    public sealed class BcsvWriter : IDisposable
    {
        private nint _handle;
        private int _disposed;   // Interlocked claim flag: 0 = live
        private BcsvLayout _layout;  // borrowed, not owned
        private BcsvRow _row;
        private string _error;   // why the last failed call failed; null: ask the handle

        /// <param name="layout">Layout defining columns. Must remain alive while writer is in use.</param>
        /// <param name="rowCodec">
        /// "flat", "zoh", "delta" (default) or, since 1.6, "delta_sparse": as delta, but
        /// columns that rarely change cost nothing. Any other name is an ArgumentException.
        /// </param>
        public BcsvWriter(BcsvLayout layout, string rowCodec = "delta")
        {
            if (layout == null)
                throw new ArgumentNullException(nameof(layout));

            _handle = NativeMethods.bcsv_writer_create_ex(layout.Handle, rowCodec);
            GC.KeepAlive(layout);   // a finalizer would destroy it under the call
            if (_handle == 0)
                throw new ArgumentException(NativeMethods.LastError(), nameof(rowCodec));
            _row = new BcsvRow(NativeMethods.bcsv_writer_row(_handle), Lease);
        }

        ~BcsvWriter() => Dispose(false);

        private NativeLease _lease;   // taken on the first loan of a row or layout
        internal NativeLease Lease => _lease.IsNone ? _lease = NativeLease.Open(writable: true) : _lease;

        public void Dispose()
        {
            Dispose(true);
            GC.SuppressFinalize(this);
        }

        private void Dispose(bool disposing)
        {
            // Interlocked claim on _disposed: Dispose racing the finalizer (or
            // another thread) tears down exactly once. Pre-1.5.20 the check-then-
            // act on _handle could double-destroy from the two paths — native now
            // refuses a second destroy, but the managed side must not attempt it.
            // (int overload: available on every runtime, unlike nint.)
            if (Interlocked.Exchange(ref _disposed, 1) != 0) return;
            _lease.Close();   // before the memory it vouches for is gone
            var handle = _handle;
            _handle = 0;
            _layout = null;          // borrowed from the handle that dies here
            if (handle != 0)
            {
                // Close before destroy so the file footer is written even when
                // only the finalizer runs: an open writer destroyed without close
                // leaves a file the reader cannot fully use.
                NativeMethods.bcsv_writer_close(handle);
                NativeMethods.bcsv_writer_destroy(handle);
            }
        }

        /// <summary>Opens a file. Throws BcsvException on failure.</summary>
        /// <summary>Opens <paramref name="filename"/> for writing.</summary>
        /// <param name="flags">
        /// File-structure flags. <b>The row-codec bits are ignored here</b> — see the
        /// remarks.
        /// </param>
        /// <remarks>
        /// <para>
        /// <see cref="FileFlags.ZeroOrderHold"/>, <see cref="FileFlags.DeltaEncoding"/> and
        /// <see cref="FileFlags.DeltaSparse"/> are <b>output-only</b>. Whatever is passed
        /// for them is discarded and replaced from the row codec chosen in the constructor,
        /// because a header claiming one codec while the rows were produced by another is a
        /// file no reader can trust.
        /// So <c>Open(path, flags: FileFlags.ZeroOrderHold)</c> compiles, looks right and
        /// does nothing: to record zero-order-hold, pass <c>"zoh"</c> to
        /// <see cref="BcsvWriter(BcsvLayout, string)"/> instead.
        /// </para>
        /// <para>
        /// The bits this argument does honour are <see cref="FileFlags.NoFileIndex"/>,
        /// <see cref="FileFlags.StreamMode"/>, <see cref="FileFlags.BatchCompress"/> and
        /// <see cref="FileFlags.ZstdCompress"/>.
        /// <see cref="FileFlags"/> reports what actually reached the header.
        /// </para>
        /// </remarks>
        public void Open(string filename, bool overwrite = false,
                         int compression = BcsvDefaults.CompressionLevel,
                         int blockSizeKb = BcsvDefaults.BlockSizeKb,
                         FileFlags flags = FileFlags.BatchCompress)
        {
            if (!TryOpen(filename, overwrite, compression, blockSizeKb, flags))
                throw new BcsvException($"Failed to open writer: {_error}");
        }

        /// <summary>
        /// Tries to open a file. Returns false on failure (no exception);
        /// <see cref="ErrorMessage"/> then says why.
        /// </summary>
        /// <remarks>
        /// The row-codec bits of <paramref name="flags"/> are ignored exactly as they
        /// are by <see cref="Open"/> — see its remarks.
        /// </remarks>
        public bool TryOpen(string filename, bool overwrite = false,
                            int compression = BcsvDefaults.CompressionLevel,
                            int blockSizeKb = BcsvDefaults.BlockSizeKb,
                            FileFlags flags = FileFlags.BatchCompress)
        {
            bool ok = NativeMethods.bcsv_writer_open(_handle, filename, overwrite,
                compression, blockSizeKb, (int)flags);
            _error = ok ? null : NativeMethods.LastError();
            return ok;
        }

        /// <summary>
        /// Metadata for the header of the next file: call before Open. It survives a crash.
        /// Each call replaces what was set before; Close() forgets it, a failed open keeps it.
        /// </summary>
        /// <exception cref="BcsvException">
        /// The file is open, or the metadata does not fit: a reserved key, an attribute of a
        /// column that the layout does not have, or a key that the footer metadata has too.
        /// </exception>
        public void SetMetadata(BcsvMetadata metadata) => Set(metadata, footer: false);

        /// <summary>
        /// Metadata for the footer, which Close() writes: call at any time before it. A
        /// stream-mode file has no footer: then this call, or Open after it, fails.
        /// </summary>
        public void SetFooterMetadata(BcsvMetadata metadata) => Set(metadata, footer: true);

        private void Set(BcsvMetadata metadata, bool footer)
        {
            if (metadata == null) throw new ArgumentNullException(nameof(metadata));
            nint native = metadata.ToNative();
            try
            {
                Require(footer ? NativeMethods.bcsv_writer_set_footer_metadata(_handle, native)
                               : NativeMethods.bcsv_writer_set_metadata(_handle, native),
                        footer ? "SetFooterMetadata" : "SetMetadata");
            }
            finally { NativeMethods.bcsv_metadata_destroy(native); }
        }

        /// <summary>
        /// Takes over the header metadata of an open reader, also keys that only a newer
        /// release knows. Call before Open.
        /// </summary>
        /// <param name="columns">
        /// For a writer with other columns: column k gets the attributes of the reader's column
        /// columns[k], or none for -1. Null if the columns are the same.
        /// </param>
        public void CopyMetadata(BcsvReader reader, int[] columns = null)
        {
            if (reader == null) throw new ArgumentNullException(nameof(reader));
            // A closed reader would give an empty copy, and the loss would go unnoticed.
            if (!reader.IsOpen) throw new BcsvException("CopyMetadata failed: the reader has no open file");
            nint native = NativeMethods.bcsv_reader_copy_header_metadata(reader.Handle);
            Require(native != 0, "CopyMetadata");
            try
            {
                if (columns != null)
                {
                    var sources = new nuint[columns.Length];
                    for (int i = 0; i < columns.Length; i++)   // -1 is SIZE_MAX there
                        sources[i] = columns[i] < 0 ? unchecked((nuint)ulong.MaxValue) : (nuint)columns[i];
                    Require(NativeMethods.bcsv_metadata_select_columns(native, sources, (nuint)sources.Length),
                            "CopyMetadata");
                }
                Require(NativeMethods.bcsv_writer_set_metadata(_handle, native), "CopyMetadata");
            }
            finally { NativeMethods.bcsv_metadata_destroy(native); }
            GC.KeepAlive(reader);
        }

        /// <summary>
        /// The creation time of the next file in seconds since 1970, 0 = unknown: call before
        /// Open. Without it Open takes the current time.
        /// </summary>
        public void SetCreationTime(long unixSeconds)
        {
            if (unixSeconds < 0) throw new ArgumentOutOfRangeException(nameof(unixSeconds));
            Require(NativeMethods.bcsv_writer_set_creation_time(_handle, (ulong)unixSeconds), "SetCreationTime");
        }

        private void Require(bool ok, string what)
        {
            if (ok) return;
            _error = NativeMethods.LastError();
            throw new BcsvException($"{what} failed: {_error}");
        }

        /// <summary>The flags actually written to the file header.</summary>
        /// <remarks>
        /// Not necessarily the flags passed to <see cref="Open"/>: the row-codec bits
        /// are replaced from the codec this writer was constructed with. Read this to
        /// find out what a file really carries rather than assuming the request was
        /// honoured. Meaningful only while the writer is open.
        /// </remarks>
        public FileFlags FileFlags => (FileFlags)NativeMethods.bcsv_writer_file_flags(_handle);

        /// <summary>
        /// Writes the last packet and the footer, and closes the file. Does nothing
        /// when no file is open.
        /// </summary>
        /// <remarks>
        /// Call this rather than leaving it to <see cref="Dispose()"/> when the data
        /// matters: most of a short recording reaches the disk only here, and
        /// <see cref="Dispose()"/> (so also the end of a <c>using</c> block) closes the
        /// file too but has to stay silent about a failure.
        /// </remarks>
        /// <exception cref="BcsvException">
        /// The file could not be finished, for example because the disk is full. The
        /// writer is closed all the same; the file is incomplete, and bcsvRepair can
        /// salvage the packets that were written.
        /// </exception>
        public void Close()
        {
            if (_handle == 0) return;
            NativeMethods.bcsv_writer_close(_handle);
            _error = NativeMethods.CloseError();
            if (_error != null)
                throw new BcsvException($"Close failed: {_error}");
        }

        public void Flush() => NativeMethods.bcsv_writer_flush(_handle);

        /// <summary>
        /// <paramref name="wait"/> = <c>false</c> (1.5.23): the same packet boundary as
        /// <see cref="Flush()"/>, so the file is identical, but the packet is compressed
        /// and written on the native background thread and the call returns without
        /// waiting. It waits only while the previous packet is still being written. A
        /// write failure is reported by a later <see cref="WriteRow"/> or <see cref="Write"/>
        /// at a packet boundary. <paramref name="wait"/> = <c>true</c> is <see cref="Flush()"/>.
        /// </summary>
        public void Flush(bool wait)
        {
            if (wait) NativeMethods.bcsv_writer_flush(_handle);
            else NativeMethods.bcsv_writer_flush_async(_handle);
        }
        public bool IsOpen => NativeMethods.bcsv_writer_is_open(_handle);

        /// <summary>
        /// True after <see cref="WriteRow"/> or <see cref="Write"/> failed on a row
        /// (for example one over the maximum row size). While poisoned, every write is
        /// refused (reported, not ignored). With a packet file codec (the default)
        /// <see cref="Flush"/> starts a new packet and clears the poison; stream files
        /// stay poisoned until closed.
        /// </summary>
        public bool IsPoisoned => NativeMethods.bcsv_writer_is_poisoned(_handle);

        public string Filename
        {
            get
            {
                var ptr = NativeMethods.bcsv_writer_filename(_handle);
                return ptr == IntPtr.Zero ? null : NativeMethods.PtrToStringAuto(ptr);
            }
        }

        /// <summary>Mutable reference to the internal row. Fill with Set*, then call WriteRow().</summary>
        public BcsvRow Row => _row;

        /// <summary>Writes the current internal row to file.</summary>
        public void WriteRow()
        {
            if (NativeMethods.bcsv_writer_next(_handle)) return;
            _error = NativeMethods.LastError();
            throw new BcsvException($"WriteRow failed: {_error}");
        }

        /// <summary>Writes an external row to file.</summary>
        public void Write(BcsvRow row)
        {
            if (NativeMethods.bcsv_writer_write(_handle, row.Handle)) return;
            _error = NativeMethods.LastError();
            throw new BcsvException($"Write failed: {_error}");
        }

        /// <summary>The columns this writer was created with. Empty once disposed.</summary>
        public BcsvLayout Layout
        {
            get
            {
                // A disposed writer has no layout to borrow; never keep that answer.
                if (_layout == null && _handle != 0)
                    _layout = new BcsvLayout(NativeMethods.bcsv_writer_layout(_handle), ownsHandle: false, this, Lease);
                return _layout ?? new BcsvLayout(0, ownsHandle: false);
            }
        }

        public long RowCount => (long)NativeMethods.bcsv_writer_index(_handle);

        public byte CompressionLevel => NativeMethods.bcsv_writer_compression_level(_handle);

        /// <summary>Why the last open, write or close failed; empty if nothing did.</summary>
        public string ErrorMessage =>
            _error ?? NativeMethods.PtrToStringUtf8(NativeMethods.bcsv_writer_error_msg(_handle));

        internal nint Handle => _handle;
    }
}