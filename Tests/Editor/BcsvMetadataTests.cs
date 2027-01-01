// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using BCSV;
using NUnit.Framework;
using UnityEngine;
using UnityEngine.TestTools;

namespace BCSV.Tests
{
    /// <summary>
    /// What 1.6 adds: metadata, creation time, footer state, BcsvFile.Convert and
    /// read-only rows of readers. Twin of BcsvMetadataTests, BcsvConvertTests and
    /// BcsvReadOnlyRowTests in the NuGet package.
    /// </summary>
    public class BcsvMetadataTests
    {
        private const int Count = 20000;   // several 64 KiB packets
        private string _dir;
        private GameObject _go;

        [SetUp]
        public void SetUp()
        {
            _dir = Path.Combine(Path.GetTempPath(), "bcsv_unity_meta_" + Guid.NewGuid().ToString("N").Substring(0, 8));
            Directory.CreateDirectory(_dir);
            _go = new GameObject("metadata");
        }

        [TearDown]
        public void TearDown()
        {
            if (_go != null) UnityEngine.Object.DestroyImmediate(_go);
            if (Directory.Exists(_dir)) Directory.Delete(_dir, true);
        }

        private string TmpFile(string name) => Path.Combine(_dir, name);

        private static BcsvLayout IdText()
        {
            var layout = new BcsvLayout();
            layout.AddColumn("id", ColumnType.Int32).AddColumn("text", ColumnType.String);
            return layout;
        }

        private static BcsvMetadata EveryType()
        {
            var m = new BcsvMetadata();
            m["null"] = null;
            m["bool"] = true;
            m["int64"] = long.MinValue;
            m["uint64"] = ulong.MaxValue;
            m["double"] = -0.125;
            m["string"] = "Grüße\0 after a NUL, \U0001F600";
            m["empty"] = "";
            m["json"] = new BcsvJson("{\"a\": [1, 2]}");
            m["bytes"] = new byte[] { 0, 1, 0, 255 };
            m["no bytes"] = new byte[0];
            m["ключ"] = 1;
            return m;
        }

        private static void AssertSame(BcsvMetadata expected, BcsvMetadata actual)
        {
            Assert.AreEqual(expected.Count, actual.Count);
            foreach (var pair in expected)
            {
                Assert.IsTrue(actual.ContainsKey(pair.Key), pair.Key);
                object value = actual[pair.Key];
                Assert.AreEqual(pair.Value?.GetType(), value?.GetType(), pair.Key);
                Assert.AreEqual(pair.Value, value, pair.Key);
            }
        }

        /// <summary>A file of 1.6 content: sparse rows, zstd, metadata, every small float type.</summary>
        private string Source(string rowCodec = "delta_sparse")
        {
            string path = TmpFile("source.bcsv");
            using (var layout = IdText())
            {
                layout.AddColumn("h", ColumnType.Float16).AddColumn("a", ColumnType.Float8E4M3)
                      .AddColumn("b", ColumnType.Float8E5M2);
                using (var writer = new BcsvWriter(layout, rowCodec))
                {
                    var header = new BcsvMetadata();
                    header["k"] = "v";
                    header.SetColumn(0, "unit", "1");
                    writer.SetMetadata(header);
                    writer.SetCreationTime(1234567890);
                    writer.Open(path, overwrite: true, blockSizeKb: 64,
                                flags: FileFlags.BatchCompress | FileFlags.ZstdCompress);
                    var footer = new BcsvMetadata();
                    footer["f"] = 1;
                    writer.SetFooterMetadata(footer);
                    for (int i = 0; i < Count; i++)
                    {
                        writer.Row.SetInt32(0, i);
                        writer.Row.SetString(1, "row-" + (i * 7919 % 100003));
                        writer.Row.SetFloat16(2, i % 2048);   // exact in Float16
                        writer.Row.SetFloat8(3, i % 8);
                        writer.Row.SetFloat8(4, i % 4);
                        writer.WriteRow();
                    }
                    writer.Close();
                }
            }
            return path;
        }

        private static int Rows(string path, bool widened = false)
        {
            using (var reader = new BcsvReader())
            {
                reader.Open(path, rebuildFooter: true);
                int i = 0;
                while (reader.ReadNext())
                {
                    var row = reader.Row;
                    Assert.AreEqual(i, row.GetInt32(0));
                    Assert.AreEqual("row-" + (i * 7919 % 100003), row.GetString(1));
                    Assert.AreEqual((float)(i % 2048), widened ? row.GetFloat(2) : row.GetFloat16(2));
                    Assert.AreEqual((float)(i % 8), widened ? row.GetFloat(3) : row.GetFloat8(3));
                    Assert.AreEqual((float)(i % 4), widened ? row.GetFloat(4) : row.GetFloat8(4));
                    i++;
                }
                return i;
            }
        }

        private static FileFlags Flags(string path)
        {
            using (var reader = new BcsvReader())
            {
                reader.Open(path, rebuildFooter: true);
                return reader.FileFlags;
            }
        }

        // ── Metadata ───────────────────────────────────────────────────

        [Test]
        public void ValuesAreStoredAsTheTypesOfAFile()
        {
            var m = new BcsvMetadata();
            m["a"] = (sbyte)-1; m["b"] = 6u; m["c"] = 7f; m["d"] = 8ul;
            Assert.IsInstanceOf<long>(m["a"]);
            Assert.IsInstanceOf<long>(m["b"]);
            Assert.IsInstanceOf<double>(m["c"]);
            Assert.IsInstanceOf<ulong>(m["d"]);
            long a;
            Assert.IsTrue(m.TryGet("a", out a));
            Assert.AreEqual(-1L, a);
            int narrow;
            Assert.IsFalse(m.TryGet("a", out narrow));
            Assert.Throws<KeyNotFoundException>(() => { var _ = m["absent"]; });
            Assert.Throws<ArgumentException>(() => m["x"] = 1.5m);
            m.SetColumn(2, "unit", "V");
            string unit;
            Assert.IsTrue(m.TryGetColumn(2, "unit", out unit));
            Assert.AreEqual("V", unit);
            Assert.AreEqual("V", m["bcsv.col.2.unit"]);
        }

        [Test]
        public void HeaderAndFooterRoundTrip()
        {
            string path = TmpFile("meta.bcsv");
            var header = EveryType();
            header.SetColumn(0, "unit", "1");
            header.SetColumn(1, "monotonic", true);
            var footer = new BcsvMetadata();
            footer["rows"] = 10;
            footer.SetColumn(1, "nulls_filled", 3ul);

            long before = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            using (var layout = IdText())
            using (var writer = new BcsvWriter(layout, "delta_sparse"))
            {
                writer.SetMetadata(header);
                writer.Open(path);
                writer.SetFooterMetadata(footer);
                for (int i = 0; i < 10; i++)
                {
                    writer.Row.SetInt32(0, i);
                    writer.WriteRow();
                }
                writer.Close();
            }

            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.IsTrue((reader.FileFlags & FileFlags.HeaderMetadata) != 0);
                Assert.IsTrue((reader.FileFlags & FileFlags.DeltaSparse) != 0);
                Assert.IsTrue(reader.HasFooter);
                Assert.That(reader.CreationTime, Is.InRange(before, DateTimeOffset.UtcNow.ToUnixTimeSeconds() + 1));
                AssertSame(header, reader.HeaderMetadata);
                AssertSame(footer, reader.FooterMetadata);
                Assert.AreEqual(EveryType().Count + 1, reader.Metadata.Count);
                Assert.AreEqual(10L, reader.Metadata["rows"]);
                Assert.IsFalse(reader.Metadata.ContainsKey("bcsv.col.0.unit"));
            }
        }

        [Test]
        public void WriterRefusesWhatItCannotStore()
        {
            using (var layout = IdText())
            using (var writer = new BcsvWriter(layout))
            {
                Assert.Throws<ArgumentNullException>(() => writer.SetMetadata(null));
                Assert.Throws<ArgumentOutOfRangeException>(() => writer.SetCreationTime(-1));
                var reserved = new BcsvMetadata();
                reserved["bcsv.new"] = 1;
                Assert.Throws<BcsvException>(() => writer.SetMetadata(reserved));
                var surrogate = new BcsvMetadata();
                surrogate["k"] = "\uD800";
                Assert.Catch<ArgumentException>(() => writer.SetMetadata(surrogate));
                writer.Open(TmpFile("open.bcsv"));
                Assert.Throws<BcsvException>(() => writer.SetMetadata(new BcsvMetadata()));
                Assert.Throws<BcsvException>(() => writer.SetCreationTime(0));
                writer.Close();
                writer.SetFooterMetadata(EveryType());
                Assert.IsFalse(writer.TryOpen(TmpFile("stream.bcsv"), flags: FileFlags.StreamMode));
            }
        }

        [Test]
        public void CopyMetadataTakesTheHeaderAndSelectsColumns()
        {
            string source = Source();
            string other = TmpFile("other.bcsv");
            using (var reader = new BcsvReader())
            using (var layout = new BcsvLayout())
            {
                reader.Open(source);
                layout.AddColumn("new", ColumnType.Int32).AddColumn("id", ColumnType.Int32);
                using (var writer = new BcsvWriter(layout))
                {
                    writer.CopyMetadata(reader, new[] { -1, 0 });
                    writer.Open(other);
                    writer.Close();
                }
                using (var writer = new BcsvWriter(reader.Layout))
                {
                    writer.CopyMetadata(reader);
                    writer.Open(TmpFile("same.bcsv"));
                    writer.Close();
                }
                reader.Close();
                using (var writer = new BcsvWriter(layout))
                    Assert.Throws<BcsvException>(() => writer.CopyMetadata(reader));
            }
            using (var check = new BcsvReader())
            {
                check.Open(other);
                Assert.AreEqual(2, check.HeaderMetadata.Count);
                Assert.AreEqual("v", check.HeaderMetadata["k"]);
                Assert.AreEqual("1", check.HeaderMetadata["bcsv.col.1.unit"]);
            }
            using (var check = new BcsvReader())
            {
                check.Open(TmpFile("same.bcsv"));
                Assert.AreEqual("1", check.HeaderMetadata["bcsv.col.0.unit"]);
                Assert.AreEqual(0, check.FooterMetadata.Count);
            }
        }

        [Test]
        public void HasFooterIsFalseForStreamAndInterruptedFiles()
        {
            string stream = TmpFile("stream.bcsv");
            string cut = TmpFile("cut.bcsv");
            var header = new BcsvMetadata();
            header["k"] = "survives";
            using (var layout = IdText())
            using (var writer = new BcsvWriter(layout))
            {
                writer.SetMetadata(header);
                writer.Open(stream, flags: FileFlags.StreamMode);
                writer.WriteRow();
                writer.Close();
                writer.SetMetadata(header);
                writer.Open(cut);
                writer.WriteRow();
                writer.Close();
            }
            byte[] bytes = File.ReadAllBytes(cut);
            Array.Resize(ref bytes, bytes.Length - 1);   // the footer is cut, the row is there
            File.WriteAllBytes(cut, bytes);

            foreach (string path in new[] { stream, cut })
            {
                using (var reader = new BcsvReader())
                {
                    if (path == cut) reader.Open(path, rebuildFooter: true);
                    else reader.Open(path);
                    Assert.IsFalse(reader.HasFooter);
                    Assert.AreEqual("survives", reader.Metadata["k"]);
                    Assert.IsTrue(reader.ReadNext());
                    Assert.IsFalse(reader.ReadNext());
                }
            }
        }

        [Test]
        public void ParseErrorCountCountsCellsAndLines()
        {
            string path = TmpFile("bad.csv");
            File.WriteAllText(path, "id,text\n1,a\nx,b\n3\n4,c\n");
            using (var layout = IdText())
            using (var reader = new BcsvCsvReader(layout))
            {
                reader.Open(path);
                int rows = 0;
                while (reader.ReadNext()) rows++;
                Assert.AreEqual(3, rows);
                Assert.AreEqual(2L, reader.ParseErrorCount);
            }
        }

        // ── Convert ────────────────────────────────────────────────────

        [Test]
        public void ConvertWithoutOptionsCopiesThePackets()
        {
            string input = Source();
            string output = TmpFile("copy.bcsv");
            var report = BcsvFile.Convert(input, output);
            Assert.AreEqual((long)Count, report.Rows);
            Assert.IsTrue(report.PacketsCopied);
            Assert.AreEqual(0, report.Changes.Count);
            CollectionAssert.AreEqual(File.ReadAllBytes(input), File.ReadAllBytes(output));
        }

        [Test]
        public void ConvertWithCreationTimeZeroGivesEqualBytes()
        {
            string input = Source(), first = TmpFile("a.bcsv"), second = TmpFile("b.bcsv");
            BcsvFile.Convert(input, first, new BcsvConvertOptions { CreationTime = 0 });
            BcsvFile.Convert(input, second, new BcsvConvertOptions { CreationTime = 0 });
            CollectionAssert.AreEqual(File.ReadAllBytes(first), File.ReadAllBytes(second));
            using (var reader = new BcsvReader())
            {
                reader.Open(first);
                Assert.AreEqual(0L, reader.CreationTime);
            }

            using var layout = IdText();
            var columns = new Dictionary<int, Array> { [0] = new[] { 1, 2 }, [1] = new[] { "a", "b" } };
            BcsvColumns.WriteColumns(first, layout, columns, 2, overwrite: true, creationTime: 0);
            BcsvColumns.WriteColumns(second, layout, columns, 2, overwrite: true, creationTime: 0);
            CollectionAssert.AreEqual(File.ReadAllBytes(first), File.ReadAllBytes(second));
        }

        [Test]
        public void ConvertTo16WithOtherCodecs()
        {
            string input = Source("delta");
            string output = TmpFile("sparse.bcsv");
            var footer = new BcsvMetadata();
            footer["g"] = 2;
            var report = BcsvFile.Convert(input, output, new BcsvConvertOptions
            {
                RowCodec = "delta_sparse",
                FileCodec = "packet_zstd_batch",
                CompressionLevel = 3,
                BlockSizeKb = 128,
                FooterMetadata = footer,
            });
            Assert.IsFalse(report.PacketsCopied);
            Assert.Greater(report.Changes.Count, 0);
            var flags = Flags(output);
            Assert.IsTrue((flags & FileFlags.DeltaSparse) != 0);
            Assert.IsTrue((flags & FileFlags.ZstdCompress) != 0);
            Assert.IsTrue((flags & FileFlags.HeaderMetadata) != 0);
            Assert.AreEqual(Count, Rows(output));
            using (var reader = new BcsvReader())
            {
                reader.Open(output);
                Assert.AreEqual(1234567890L, reader.CreationTime);
                Assert.AreEqual(2L, reader.FooterMetadata["g"]);
                Assert.AreEqual(1L, reader.FooterMetadata["f"]);   // merged into those of the input
            }
        }

        [Test]
        public void ConvertTo15LosesNothingWithoutAnOption()
        {
            string input = Source();
            string output = TmpFile("old.bcsv");
            var options = new BcsvConvertOptions { Target = BcsvFormat.V1_5 };
            Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output, options));
            options.DropMetadata = true;
            Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output, options));
            Assert.IsFalse(File.Exists(output));
            options.WidenSmallFloats = true;

            var report = BcsvFile.Convert(input, output, options);
            Assert.AreEqual((long)Count, report.Rows);
            Assert.Greater(report.Changes.Count, 0);
            Assert.AreEqual("BCSV", Encoding.ASCII.GetString(File.ReadAllBytes(output), 0, 4));
            var flags = Flags(output);
            Assert.AreEqual(FileFlags.None, flags & (FileFlags.DeltaSparse | FileFlags.ZstdCompress |
                                                     FileFlags.HeaderMetadata | FileFlags.SchemaSection));
            Assert.AreEqual(Count, Rows(output, widened: true));
        }

        [Test]
        public void ConvertAcceptsInterruptedAndRefusesDamagedInput()
        {
            string input = Source();
            byte[] bytes = File.ReadAllBytes(input);
            byte[] cut = new byte[bytes.Length * 6 / 10];
            Array.Copy(bytes, cut, cut.Length);
            string interrupted = TmpFile("interrupted.bcsv");
            File.WriteAllBytes(interrupted, cut);
            var report = BcsvFile.Convert(interrupted, TmpFile("whole.bcsv"));
            Assert.Greater(report.Changes.Count, 0);
            Assert.AreEqual(report.Rows, (long)Rows(TmpFile("whole.bcsv")));

            for (int i = bytes.Length / 2; i < bytes.Length / 2 + 8; i++) bytes[i] ^= 0xFF;
            File.WriteAllBytes(input, bytes);
            string output = TmpFile("out.bcsv");
            Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output));
            Assert.IsFalse(File.Exists(output));
            report = BcsvFile.Convert(input, output, new BcsvConvertOptions { Salvage = true });
            Assert.That(report.Rows, Is.InRange(1L, (long)Count - 1));
            Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output));   // exists
            BcsvFile.Convert(input, output, new BcsvConvertOptions { Salvage = true, Overwrite = true });
        }

        // ── Read-only rows ─────────────────────────────────────────────

        private static void AssertReadOnly(BcsvRow row)
        {
            var changes = new Action[]
            {
                () => row.SetBool(0, true), () => row.SetUInt8(0, 1), () => row.SetUInt16(0, 1),
                () => row.SetUInt32(0, 1), () => row.SetUInt64(0, 1), () => row.SetInt8(0, 1),
                () => row.SetInt16(0, 1), () => row.SetInt32(0, 1), () => row.SetInt64(0, 1),
                () => row.SetFloat(0, 1), () => row.SetDouble(0, 1), () => row.SetFloat16(0, 1),
                () => row.SetFloat8(0, 1), () => row.SetString(1, "x"), () => row.Set(0, 1),
                () => row.SetBools(0, new bool[1]), () => row.SetUInt8s(0, new byte[1]),
                () => row.SetUInt16s(0, new ushort[1]), () => row.SetUInt32s(0, new uint[1]),
                () => row.SetUInt64s(0, new ulong[1]), () => row.SetInt8s(0, new sbyte[1]),
                () => row.SetInt16s(0, new short[1]), () => row.SetInt32s(0, new int[1]),
                () => row.SetInt64s(0, new long[1]), () => row.SetFloats(0, new float[1]),
                () => row.SetDoubles(0, new double[1]), () => row.Clear(),
            };
            foreach (var change in changes) Assert.Throws<InvalidOperationException>(() => change());
        }

        [Test]
        public void RowsOfReadersAndSamplersAreReadOnly()
        {
            string path = Source();
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.IsTrue(reader.ReadNext());
                AssertReadOnly(reader.Row);
                Assert.AreEqual(0, reader.Row.GetInt32(0));

                using (var sampler = new BcsvSampler(reader))
                {
                    Assert.IsTrue(sampler.Next());
                    AssertReadOnly(sampler.Row);
                    sampler.SetSelection("X[0][0]");
                    Assert.IsTrue(sampler.Next());
                    AssertReadOnly(sampler.Row);
                }

                using (var writer = new BcsvWriter(reader.Layout))
                {
                    writer.Open(TmpFile("pass.bcsv"));
                    writer.Write(reader.Row);   // passing a reader's row on is a read
                    writer.Row.SetInt32(0, 1);
                    writer.Row.Clear();
                    writer.Close();
                }
            }

            string csv = TmpFile("in.csv");
            File.WriteAllText(csv, "id,text\n1,a\n");
            using (var layout = IdText())
            using (var reader = new BcsvCsvReader(layout))
            {
                reader.Open(csv);
                Assert.IsTrue(reader.ReadNext());
                AssertReadOnly(reader.Row);
            }
        }

        // ── Components ─────────────────────────────────────────────────

        [Test]
        public void RecorderWritesItsMetadata()
        {
            var rec = _go.AddComponent<BcsvRecorder>();
            rec.recordOnStart = false;
            rec.pacing = BcsvRecorder.Pacing.External;
            rec.outputPath = TmpFile("rec.bcsv");
            rec.rowCodec = "delta_sparse";
            int i = 0;
            rec.Track("i", () => i);
            var header = new BcsvMetadata();
            header["scene"] = "test";
            header.SetColumn(0, "unit", "1");
            rec.Metadata = header;
            Assert.IsTrue(rec.BeginRecording());
            for (i = 0; i < 5; i++) rec.Advance(0.001f);
            var footer = new BcsvMetadata();
            footer["samples"] = rec.RowsWritten;
            rec.FooterMetadata = footer;
            rec.EndRecording();

            using (var reader = new BcsvReader())
            {
                reader.Open(rec.outputPath);
                Assert.IsTrue((reader.FileFlags & FileFlags.DeltaSparse) != 0);
                AssertSame(header, reader.HeaderMetadata);
                Assert.AreEqual(5L, reader.FooterMetadata["samples"]);
            }
        }

        [Test]
        public void RecorderDoesNotStartWithMetadataItCannotStore()
        {
            var rec = _go.AddComponent<BcsvRecorder>();
            rec.recordOnStart = false;
            rec.pacing = BcsvRecorder.Pacing.External;
            rec.outputPath = TmpFile("bad.bcsv");
            rec.Track("i", () => 1);
            rec.Metadata = new BcsvMetadata();
            rec.Metadata.SetColumn(5, "unit", "m");
            LogAssert.Expect(LogType.Error, new System.Text.RegularExpressions.Regex("could not create the writer"));
            Assert.IsFalse(rec.BeginRecording());
            Assert.IsFalse(rec.IsRecording);
            Assert.IsFalse(File.Exists(rec.outputPath));
        }

        [Test]
        public void PlayerPlaysSparseRowsInZstdPackets()
        {
            var player = _go.AddComponent<BcsvPlayer>();
            player.playOnStart = false;
            player.pacing = BcsvPlayer.Pacing.External;
            player.inputPath = Source();
            var ids = new List<int>();
            var texts = new List<string>();
            player.BindInt32("id", v => ids.Add(v)).BindString("text", v => texts.Add(v));

            Assert.IsTrue(player.BeginPlayback());
            while (player.Trigger()) { }
            Assert.IsTrue(player.Seek(1234));
            player.EndPlayback();

            Assert.AreEqual(Count + 1, ids.Count);
            Assert.AreEqual(Count - 1, ids[Count - 1]);
            Assert.AreEqual(1234, ids[Count]);
            Assert.AreEqual("row-" + (1234 * 7919 % 100003), texts[Count]);
            Assert.AreEqual(0L, player.FailedRows);
        }
    }
}
