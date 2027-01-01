// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace BCSV
{
    /// <summary>What <see cref="BcsvFile.Convert"/> changes. The default of every setting keeps the input's.</summary>
    public sealed class BcsvConvertOptions
    {
        /// <summary>For 1.5, codecs that it lacks become "delta" and "packet_lz4_batch".</summary>
        public BcsvFormat Target { get; set; } = BcsvFormat.V1_6;
        /// <summary>"flat", "zoh", "delta" or "delta_sparse"; null: as in the input.</summary>
        public string RowCodec { get; set; }
        /// <summary>
        /// "stream", "stream_lz4", "packet", "packet_lz4", "packet_lz4_batch" or
        /// "packet_zstd_batch"; null: as in the input.
        /// </summary>
        public string FileCodec { get; set; }
        /// <summary>Merged into the header metadata of the input: a pair replaces that of its key.</summary>
        public BcsvMetadata HeaderMetadata { get; set; }
        /// <summary>Likewise for the footer.</summary>
        public BcsvMetadata FooterMetadata { get; set; }
        /// <summary>1 to 9; 0: as in the input, or the default if the compression changes.</summary>
        public int CompressionLevel { get; set; }
        /// <summary>Packet size, 64 to 1048576; 0: as in the input.</summary>
        public int BlockSizeKb { get; set; }
        /// <summary>Leave out the metadata of the input, which 1.5 does not have.</summary>
        public bool DropMetadata { get; set; }
        /// <summary>Only for 1.5: store Float16 and Float8 columns as Float instead of failing.</summary>
        public bool WidenSmallFloats { get; set; }
        /// <summary>Convert the rows before the first damage instead of failing.</summary>
        public bool Salvage { get; set; }
        /// <summary>Replace an existing output file.</summary>
        public bool Overwrite { get; set; }
        /// <summary>Seconds since 1970 for the header, 0 = unknown; null: as in the input.</summary>
        public long? CreationTime { get; set; }
    }

    /// <summary>What <see cref="BcsvFile.Convert"/> did.</summary>
    public sealed class BcsvConvertReport
    {
        internal BcsvConvertReport(long rows, bool packetsCopied, IReadOnlyList<string> changes)
        {
            Rows = rows;
            PacketsCopied = packetsCopied;
            Changes = changes;
        }

        /// <summary>Rows in the output.</summary>
        public long Rows { get; }
        /// <summary>The data was copied, not decoded and written again.</summary>
        public bool PacketsCopied { get; }
        /// <summary>What differs from the input, in words.</summary>
        public IReadOnlyList<string> Changes { get; }
    }

    /// <summary>Operations on whole files.</summary>
    public static class BcsvFile
    {
        /// <summary>
        /// Writes a file of any readable version to another path, with other codecs or
        /// metadata, or so that programs of bcsv 1.5 can read it. The input stays unchanged,
        /// and the output is read back and compared before it gets its name.
        /// </summary>
        /// <remarks>
        /// An interrupted recording (no footer, the last packet or row may be cut) is no
        /// error: all complete rows are converted, and <see cref="BcsvConvertReport.Changes"/>
        /// says that data may be missing.
        /// </remarks>
        /// <exception cref="BcsvException">
        /// The file is damaged (unless <see cref="BcsvConvertOptions.Salvage"/> is set), the
        /// target cannot hold something of it, or the output cannot be written. There is no
        /// output then, and an existing one is unchanged.
        /// </exception>
        public static BcsvConvertReport Convert(string input, string output, BcsvConvertOptions options = null)
        {
            if (input == null) throw new ArgumentNullException(nameof(input));
            if (output == null) throw new ArgumentNullException(nameof(output));
            options ??= new BcsvConvertOptions();
            if (options.CreationTime < 0) throw new ArgumentOutOfRangeException(nameof(options), "CreationTime is negative");

            var native = new NativeMethods.ConvertOptions
            {
                struct_size = (nuint)Marshal.SizeOf<NativeMethods.ConvertOptions>(),
                target = options.Target,
                compression_level = options.CompressionLevel,
                block_size_kb = options.BlockSizeKb,
                drop_metadata = (byte)(options.DropMetadata ? 1 : 0),
                widen_small_floats = (byte)(options.WidenSmallFloats ? 1 : 0),
                salvage = (byte)(options.Salvage ? 1 : 0),
                overwrite = (byte)(options.Overwrite ? 1 : 0),
            };
            var report = new NativeMethods.ConvertReport
            {
                struct_size = (nuint)Marshal.SizeOf<NativeMethods.ConvertReport>(),
            };
            try
            {
                native.row_codec = Marshal.StringToCoTaskMemUTF8(options.RowCodec);
                native.file_codec = Marshal.StringToCoTaskMemUTF8(options.FileCodec);
                if (options.CreationTime is long time)
                {
                    native.creation_time = Marshal.AllocCoTaskMem(sizeof(long));
                    Marshal.WriteInt64(native.creation_time, time);
                }
                if (options.HeaderMetadata != null) native.header_metadata = options.HeaderMetadata.ToNative();
                if (options.FooterMetadata != null) native.footer_metadata = options.FooterMetadata.ToNative();

                if (!NativeMethods.bcsv_convert_file(input, output, ref native, ref report))
                    NativeMethods.ThrowLastError("Convert failed");

                // The texts belong to the library until this thread converts again.
                var changes = new string[(int)report.change_count];
                for (int i = 0; i < changes.Length; i++)
                    changes[i] = NativeMethods.PtrToStringUtf8(Marshal.ReadIntPtr(report.changes, i * IntPtr.Size));
                return new BcsvConvertReport((long)report.rows, report.packets_copied != 0, changes);
            }
            finally
            {
                Marshal.FreeCoTaskMem(native.row_codec);
                Marshal.FreeCoTaskMem(native.file_codec);
                Marshal.FreeCoTaskMem(native.creation_time);
                if (native.header_metadata != 0) NativeMethods.bcsv_metadata_destroy(native.header_metadata);
                if (native.footer_metadata != 0) NativeMethods.bcsv_metadata_destroy(native.footer_metadata);
            }
        }
    }
}
