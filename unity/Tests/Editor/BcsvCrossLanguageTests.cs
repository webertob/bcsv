// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using BCSV;
using NUnit.Framework;

namespace BCSV.Tests
{

    /// <summary>
    /// The Unity side of the cross-language matrix (tests/matrix/README.md): every writer makes
    /// the committed fixtures, and every reader reads them and the golden files of released
    /// versions. Twin of csharp/tests/Bcsv.Tests/BcsvCrossLanguageTests.cs.
    /// </summary>
    /// <remarks>The fixtures are part of the repository, not of the package: elsewhere the tests are ignored.</remarks>
    public class BcsvCrossLanguageTests
    {
        private const long CreationTime = 1700000000;
        private const int FlushAfter = 8;

        // Lazy: without the repository the test cases are empty instead of failing to load.
        private static readonly string Tests = FindTests();
        private static readonly string Matrix = Tests == null ? null : Path.Combine(Tests, "matrix");
        private static readonly string Golden = Tests == null ? null : Path.Combine(Tests, "golden", "data");

        private static readonly string[] RowCodecs = { "flat", "zoh", "delta", "delta_sparse" };

        // name: flags, compression level, the bytes do not depend on a library version
        private static readonly (string Name, FileFlags Flags, int Level, bool SameBytes, bool Plain)[] FileCodecs =
        {
            ("stream", FileFlags.StreamMode, 0, true, true),
            ("stream_lz4", FileFlags.StreamMode, 1, false, false),
            ("packet", FileFlags.None, 0, true, true),
            ("packet_lz4", FileFlags.None, 1, false, false),
            ("packet_lz4_batch", FileFlags.BatchCompress, 6, false, false),
            ("packet_zstd_batch", FileFlags.BatchCompress | FileFlags.ZstdCompress, 3, true, true),
        };

        private string _tmpDir;

        [SetUp]
        public void SetUp()
        {
            if (Tests == null) Assert.Ignore("tests/matrix of the repository is not beside the package");
            _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_unity_matrix_" + Guid.NewGuid().ToString("N").Substring(0, 8));
            Directory.CreateDirectory(_tmpDir);
        }

        [TearDown]
        public void TearDown()
        {
            if (_tmpDir != null && Directory.Exists(_tmpDir)) Directory.Delete(_tmpDir, true);
        }

        private string TmpFile(string name) => Path.Combine(_tmpDir, name);

        private static string FindTests()
        {
            var package = UnityEditor.PackageManager.PackageInfo.FindForAssembly(typeof(BcsvCrossLanguageTests).Assembly);
            if (package == null) return null;
            string tests = Path.Combine(package.resolvedPath, "..", "tests");
            return File.Exists(Path.Combine(tests, "matrix", "data.tsv")) ? Path.GetFullPath(tests) : null;
        }

        // ── data.tsv ───────────────────────────────────────────────────────

        private sealed class Table
        {
            public string[] Names = null;
            public ColumnType[] Types = null;
            public string[][] Rows = null;
        }

        private static readonly Table Data = Tests == null ? new Table { Names = new string[0], Types = new ColumnType[0], Rows = new string[0][] } : LoadTable();

        private static Table LoadTable()
        {
            var names = new Dictionary<string, ColumnType>
            {
                ["bool"] = ColumnType.Bool, ["uint8"] = ColumnType.UInt8, ["uint16"] = ColumnType.UInt16,
                ["uint32"] = ColumnType.UInt32, ["uint64"] = ColumnType.UInt64, ["int8"] = ColumnType.Int8,
                ["int16"] = ColumnType.Int16, ["int32"] = ColumnType.Int32, ["int64"] = ColumnType.Int64,
                ["float"] = ColumnType.Float, ["double"] = ColumnType.Double, ["string"] = ColumnType.String,
                ["float16"] = ColumnType.Float16, ["float8_e4m3"] = ColumnType.Float8E4M3,
                ["float8_e5m2"] = ColumnType.Float8E5M2,
            };
            var lines = File.ReadAllText(Path.Combine(Matrix, "data.tsv"), Encoding.UTF8).Replace("\r", "").TrimEnd('\n').Split('\n');
            return new Table
            {
                Names = lines[0].Split('\t'),
                Types = lines[1].Split('\t').Select(t => names[t]).ToArray(),
                Rows = lines.Skip(2).Select(l => l.Split('\t')).ToArray(),
            };
        }

        // "nan" is the positive quiet NaN in every language; .NET's NaN is the negative one.
        private static float ParseFloat(string s) => s switch
        {
            "nan" => BitConverter.Int32BitsToSingle(0x7FC00000),
            "-0" => BitConverter.Int32BitsToSingle(int.MinValue),   // Mono parses it as +0
            "inf" => float.PositiveInfinity,
            "-inf" => float.NegativeInfinity,
            _ => float.Parse(s, CultureInfo.InvariantCulture),
        };

        private static double ParseDouble(string s) => s switch
        {
            "nan" => BitConverter.Int64BitsToDouble(0x7FF8000000000000),
            "-0" => BitConverter.Int64BitsToDouble(long.MinValue),
            "inf" => double.PositiveInfinity,
            "-inf" => double.NegativeInfinity,
            _ => double.Parse(s, CultureInfo.InvariantCulture),
        };

        private static bool IsSmall(ColumnType t) => t is ColumnType.Float16 or ColumnType.Float8E4M3 or ColumnType.Float8E5M2;

        private static BcsvLayout Layout()
        {
            var layout = new BcsvLayout();
            for (int c = 0; c < Data.Names.Length; c++) layout.AddColumn(Data.Names[c], Data.Types[c]);
            return layout;
        }

        private static void SetRow(BcsvRow row, int r)
        {
            var inv = CultureInfo.InvariantCulture;
            for (int c = 0; c < Data.Names.Length; c++)
            {
                string s = Data.Rows[r][c];
                switch (Data.Types[c])
                {
                    case ColumnType.Bool: row.SetBool(c, s == "1"); break;
                    case ColumnType.UInt8: row.SetUInt8(c, byte.Parse(s, inv)); break;
                    case ColumnType.UInt16: row.SetUInt16(c, ushort.Parse(s, inv)); break;
                    case ColumnType.UInt32: row.SetUInt32(c, uint.Parse(s, inv)); break;
                    case ColumnType.UInt64: row.SetUInt64(c, ulong.Parse(s, inv)); break;
                    case ColumnType.Int8: row.SetInt8(c, sbyte.Parse(s, inv)); break;
                    case ColumnType.Int16: row.SetInt16(c, short.Parse(s, inv)); break;
                    case ColumnType.Int32: row.SetInt32(c, int.Parse(s, inv)); break;
                    case ColumnType.Int64: row.SetInt64(c, long.Parse(s, inv)); break;
                    case ColumnType.Float: row.SetFloat(c, ParseFloat(s)); break;
                    case ColumnType.Double: row.SetDouble(c, ParseDouble(s)); break;
                    case ColumnType.String: row.SetString(c, s); break;
                    case ColumnType.Float16: row.SetFloat16(c, ParseFloat(s)); break;
                    default: row.SetFloat8(c, ParseFloat(s)); break;
                }
            }
        }

        // ── The canonical form of a row, the same in every language ────────

        private static void PutFloat(BinaryWriter w, float v) =>
            w.Write(float.IsNaN(v) ? 0x7FC00000 : BitConverter.SingleToInt32Bits(v));

        private static void PutDouble(BinaryWriter w, double v) =>
            w.Write(double.IsNaN(v) ? 0x7FF8000000000000 : BitConverter.DoubleToInt64Bits(v));

        private static void PutString(BinaryWriter w, string s)
        {
            // Bytes that are not UTF-8, which some golden files have, arrive as U+FFFD.
            if (s.IndexOf('\uFFFD') >= 0)
            {
                w.Write(-1);
                return;
            }
            var bytes = Encoding.UTF8.GetBytes(s);
            w.Write(bytes.Length);
            w.Write(bytes);
        }

        private static byte[] Canonical(BcsvRow row, ColumnType[] types)
        {
            var bytes = new MemoryStream();
            var w = new BinaryWriter(bytes);
            Assert.AreEqual(types.Length, row.ColumnCount);
            for (int c = 0; c < types.Length; c++)
            {
                switch (types[c])
                {
                    case ColumnType.Bool: w.Write(row.GetBool(c)); break;
                    case ColumnType.UInt8: w.Write(row.GetUInt8(c)); break;
                    case ColumnType.UInt16: w.Write(row.GetUInt16(c)); break;
                    case ColumnType.UInt32: w.Write(row.GetUInt32(c)); break;
                    case ColumnType.UInt64: w.Write(row.GetUInt64(c)); break;
                    case ColumnType.Int8: w.Write(row.GetInt8(c)); break;
                    case ColumnType.Int16: w.Write(row.GetInt16(c)); break;
                    case ColumnType.Int32: w.Write(row.GetInt32(c)); break;
                    case ColumnType.Int64: w.Write(row.GetInt64(c)); break;
                    case ColumnType.Float: PutFloat(w, row.GetFloat(c)); break;
                    case ColumnType.Double: PutDouble(w, row.GetDouble(c)); break;
                    case ColumnType.String: PutString(w, row.GetString(c)); break;
                    case ColumnType.Float16: PutFloat(w, row.GetFloat16(c)); break;
                    default: PutFloat(w, row.GetFloat8(c)); break;
                }
            }
            return bytes.ToArray();
        }

        // The raw bits that a column buffer has for a small float, decoded without the library.
        private static float Decode(ColumnType type, int bits)
        {
            int mantissaBits = type == ColumnType.Float16 ? 10 : type == ColumnType.Float8E4M3 ? 3 : 2;
            int exponentBits = type == ColumnType.Float16 ? 5 : type == ColumnType.Float8E4M3 ? 4 : 5;
            int bias = (1 << (exponentBits - 1)) - 1;
            float sign = (bits >> (mantissaBits + exponentBits) & 1) == 1 ? -1f : 1f;
            int e = bits >> mantissaBits & ((1 << exponentBits) - 1);
            int m = bits & ((1 << mantissaBits) - 1);
            float unit = MathF.Pow(2, -mantissaBits);
            if (type == ColumnType.Float8E4M3 ? e == 15 && m == 7 : e == 31 && m != 0) return ParseFloat("nan");
            if (type != ColumnType.Float8E4M3 && e == 31) return sign * float.PositiveInfinity;
            return sign * (e == 0 ? m * unit * MathF.Pow(2, 1 - bias) : (1 + m * unit) * MathF.Pow(2, e - bias));
        }

        private static byte[] Canonical(ColumnData data, int r, ColumnType[] types)
        {
            var bytes = new MemoryStream();
            var w = new BinaryWriter(bytes);
            for (int c = 0; c < types.Length; c++)
            {
                Assert.AreEqual(types[c], data.GetColumnType(c));
                switch (types[c])
                {
                    case ColumnType.Bool: w.Write(data.GetColumn<bool>(c)[r]); break;
                    case ColumnType.UInt8: w.Write(data.GetColumn<byte>(c)[r]); break;
                    case ColumnType.UInt16: w.Write(data.GetColumn<ushort>(c)[r]); break;
                    case ColumnType.UInt32: w.Write(data.GetColumn<uint>(c)[r]); break;
                    case ColumnType.UInt64: w.Write(data.GetColumn<ulong>(c)[r]); break;
                    case ColumnType.Int8: w.Write(data.GetColumn<sbyte>(c)[r]); break;
                    case ColumnType.Int16: w.Write(data.GetColumn<short>(c)[r]); break;
                    case ColumnType.Int32: w.Write(data.GetColumn<int>(c)[r]); break;
                    case ColumnType.Int64: w.Write(data.GetColumn<long>(c)[r]); break;
                    case ColumnType.Float: PutFloat(w, data.GetColumn<float>(c)[r]); break;
                    case ColumnType.Double: PutDouble(w, data.GetColumn<double>(c)[r]); break;
                    case ColumnType.String: PutString(w, data.GetStringColumn(c)[r]); break;
                    case ColumnType.Float16: PutFloat(w, Decode(types[c], data.GetColumn<ushort>(c)[r])); break;
                    default: PutFloat(w, Decode(types[c], data.GetColumn<byte>(c)[r])); break;
                }
            }
            return bytes.ToArray();
        }

        // What data.tsv says, without the library.
        private static readonly byte[][] Expected = Data.Rows.Select(cells =>
        {
            var inv = CultureInfo.InvariantCulture;
            var bytes = new MemoryStream();
            var w = new BinaryWriter(bytes);
            for (int c = 0; c < cells.Length; c++)
            {
                string s = cells[c];
                switch (Data.Types[c])
                {
                    case ColumnType.Bool: w.Write(s == "1"); break;
                    case ColumnType.UInt8: w.Write(byte.Parse(s, inv)); break;
                    case ColumnType.UInt16: w.Write(ushort.Parse(s, inv)); break;
                    case ColumnType.UInt32: w.Write(uint.Parse(s, inv)); break;
                    case ColumnType.UInt64: w.Write(ulong.Parse(s, inv)); break;
                    case ColumnType.Int8: w.Write(sbyte.Parse(s, inv)); break;
                    case ColumnType.Int16: w.Write(short.Parse(s, inv)); break;
                    case ColumnType.Int32: w.Write(int.Parse(s, inv)); break;
                    case ColumnType.Int64: w.Write(long.Parse(s, inv)); break;
                    case ColumnType.Double: PutDouble(w, ParseDouble(s)); break;
                    case ColumnType.String: PutString(w, s); break;
                    default: PutFloat(w, ParseFloat(s)); break;
                }
            }
            return bytes.ToArray();
        }).ToArray();

        private static void CheckRows(IReadOnlyList<byte[]> rows)
        {
            Assert.AreEqual(Expected.Length, rows.Count);
            for (int r = 0; r < rows.Count; r++)
                Assert.IsTrue(Expected[r].SequenceEqual(rows[r]), $"row {r} differs");
        }

        // ── Metadata ───────────────────────────────────────────────────────

        private static BcsvMetadata Header()
        {
            var m = new BcsvMetadata
            {
                ["test.null"] = null,
                ["test.bool"] = true,
                ["test.int"] = long.MinValue,
                ["test.uint"] = ulong.MaxValue,
                ["test.double"] = 0.1,
                ["test.string"] = "Grüße\0€",
                ["test.json"] = new BcsvJson("{\"a\":[1,2.5,true,null],\"ü\":\"x\"}"),
                ["test.bytes"] = new byte[] { 0, 1, 255, 0 },
            };
            m.SetColumn(0, "index", true);
            m.SetColumn(9, "unit", "m/s");
            m.SetColumn(9, "description", "speed");
            return m;
        }

        private static BcsvMetadata Footer()
        {
            var m = new BcsvMetadata { ["test.rows"] = 20L, ["test.note"] = "done" };
            m.SetColumn(9, "nulls_filled", 3UL);
            return m;
        }

        private static void SameMetadata(BcsvMetadata expected, BcsvMetadata actual)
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

        private static void CheckMetadata(BcsvReader reader, bool plain, bool stream)
        {
            var header = plain ? new BcsvMetadata() : Header();
            var footer = plain || stream ? new BcsvMetadata() : Footer();
            SameMetadata(header, reader.HeaderMetadata);
            SameMetadata(footer, reader.FooterMetadata);
            var user = new BcsvMetadata();
            foreach (var pair in header.Concat(footer))
                if (!pair.Key.StartsWith("bcsv.", StringComparison.Ordinal)) user[pair.Key] = pair.Value;
            SameMetadata(user, reader.Metadata);
            Assert.AreEqual(!stream, reader.HasFooter);
            Assert.AreEqual(CreationTime, reader.CreationTime);
            Assert.AreEqual(!plain, reader.FileFlags.HasFlag(FileFlags.HeaderMetadata));
        }

        // ── Files ──────────────────────────────────────────────────────────

        private static string Fixture(string rowCodec, string fileCodec, bool plain = false) =>
            Path.Combine(Matrix, "files", $"{rowCodec}_{fileCodec}{(plain ? "_plain" : "")}.bcsv");

        // Equal, but for what a patch release changes: the patch byte at offset 14 and the header checksum.
        private static void SameFile(string actual, string expected)
        {
            byte[] a = File.ReadAllBytes(actual), b = File.ReadAllBytes(expected);
            Assert.AreEqual(b.Length, a.Length);
            var differ = Enumerable.Range(0, a.Length).Where(i => a[i] != b[i]).ToList();
            Assert.IsTrue(differ.Count == 0 || differ[0] == 14 && differ.Count <= 5 &&
                        (differ.Count == 1 || differ[differ.Count - 1] - differ[1] < 4),
                        $"{Path.GetFileName(expected)}: {differ.Count} bytes differ, first at {differ.FirstOrDefault()}");
        }

        private static ColumnType[] Types(bool widened) =>
            widened ? Data.Types.Select(t => IsSmall(t) ? ColumnType.Float : t).ToArray() : Data.Types;

        /// <summary>Every reader of the package on a file that holds data.tsv.</summary>
        private static void CheckEveryReader(string path, bool stream, bool widened = false)
        {
            var types = Types(widened);
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                CollectionAssert.AreEqual(Data.Names, Enumerable.Range(0, types.Length).Select(c => reader.Layout.ColumnName(c)).ToArray());
                CollectionAssert.AreEqual(types, Enumerable.Range(0, types.Length).Select(c => reader.Layout.ColumnType(c)).ToArray());
                var rows = new List<byte[]>();
                while (reader.ReadNext()) rows.Add(Canonical(reader.Row, types));
                CheckRows(rows);
                if (!stream)
                {
                    Assert.AreEqual(Expected.Length, reader.RowCount);
                    var byIndex = new byte[Expected.Length][];
                    for (int r = Expected.Length - 1; r >= 0; r--)
                    {
                        Assert.IsTrue(reader.Read(r), reader.ErrorMessage);
                        byIndex[r] = Canonical(reader.Row, types);
                    }
                    CheckRows(byIndex);
                }
            }
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                CheckRows(reader.Select(row => Canonical(row, types)).ToList());
            }
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                var rows = new List<byte[]>();
                while (reader.ReadBatch(7) is { } batch)
                {
                    using (batch)
                        for (int r = 0; r < batch.RowCount; r++) rows.Add(Canonical(batch, r, types));
                }
                CheckRows(rows);
            }
            using (var data = BcsvColumns.ReadColumns(path))
                CheckRows(Enumerable.Range(0, data.RowCount).Select(r => Canonical(data, r, types)).ToList());
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                using var sampler = new BcsvSampler(reader);
                sampler.SetSelection("X[0][*]");
                var rows = new List<byte[]>();
                while (sampler.Next()) rows.Add(Canonical(sampler.Row, types));
                CheckRows(rows);
            }
        }

        public static IEnumerable<object[]> Cases() =>
            from rowCodec in RowCodecs
            from fc in FileCodecs
            from plain in fc.Plain ? new[] { false, true } : new[] { false }
            select new object[] { rowCodec, fc.Name, plain };

        [TestCaseSource(nameof(Cases))]
        public void EveryReader_ReadsTheFixture(string rowCodec, string fileCodec, bool plain)
        {
            bool stream = fileCodec.StartsWith("stream", StringComparison.Ordinal);
            string path = Fixture(rowCodec, fileCodec, plain);
            CheckEveryReader(path, stream);
            using var reader = new BcsvReader();
            reader.Open(path);
            CheckMetadata(reader, plain, stream);
        }

        // ── Writers ────────────────────────────────────────────────────────

        [TestCaseSource(nameof(Cases))]
        public void Writer_MakesTheFixture(string rowCodec, string fileCodec, bool plain)
        {
            var fc = FileCodecs.Single(f => f.Name == fileCodec);
            bool stream = fileCodec.StartsWith("stream", StringComparison.Ordinal);
            string fixture = Fixture(rowCodec, fileCodec, plain);
            using var layout = Layout();
            // WriteRow() of the writer's row, and Write() of the rows of a reader
            foreach (bool copy in new[] { false, true })
            {
                string path = TmpFile(copy ? "copy.bcsv" : "row.bcsv");
                using var source = new BcsvReader();
                if (copy) source.Open(fixture);
                using (var writer = new BcsvWriter(layout, rowCodec))
                {
                    writer.SetCreationTime(CreationTime);
                    if (!plain) writer.SetMetadata(Header());
                    writer.Open(path, compression: fc.Level, blockSizeKb: 64, flags: fc.Flags);
                    if (!plain && !stream) writer.SetFooterMetadata(Footer());
                    for (int r = 0; r < Data.Rows.Length; r++)
                    {
                        if (r == FlushAfter) writer.Flush();
                        if (copy)
                        {
                            Assert.IsTrue(source.ReadNext());
                            writer.Write(source.Row);
                        }
                        else
                        {
                            SetRow(writer.Row, r);
                            writer.WriteRow();
                        }
                    }
                    writer.Close();
                }
                if (fc.SameBytes) SameFile(path, fixture);
                using var reader = new BcsvReader();
                reader.Open(path);
                Assert.AreEqual(fc.Level, reader.CompressionLevel);
                CheckMetadata(reader, plain, stream);
                var rows = new List<byte[]>();
                while (reader.ReadNext()) rows.Add(Canonical(reader.Row, Data.Types));
                CheckRows(rows);
            }
        }

        [TestCase("flat")]
        [TestCase("zoh")]
        [TestCase("delta")]
        [TestCase("delta_sparse")]
        public void WriteColumns_HoldsWhatReadColumnsGives(string rowCodec)
        {
            string path = TmpFile("columns.bcsv");
            using (var data = BcsvColumns.ReadColumns(Fixture(rowCodec, "packet")))
            {
                var columns = new Dictionary<int, Array>();
                for (int c = 0; c < data.ColumnCount; c++)
                {
                    columns[c] = data.GetColumnType(c) switch
                    {
                        ColumnType.Bool => data.GetColumn<bool>(c),
                        ColumnType.UInt8 or ColumnType.Float8E4M3 or ColumnType.Float8E5M2 => data.GetColumn<byte>(c),
                        ColumnType.UInt16 or ColumnType.Float16 => data.GetColumn<ushort>(c),
                        ColumnType.UInt32 => data.GetColumn<uint>(c),
                        ColumnType.UInt64 => data.GetColumn<ulong>(c),
                        ColumnType.Int8 => data.GetColumn<sbyte>(c),
                        ColumnType.Int16 => data.GetColumn<short>(c),
                        ColumnType.Int32 => data.GetColumn<int>(c),
                        ColumnType.Int64 => data.GetColumn<long>(c),
                        ColumnType.Float => data.GetColumn<float>(c),
                        ColumnType.Double => data.GetColumn<double>(c),
                        _ => data.GetStringColumn(c),
                    };
                }
                using var layout = Layout();
                BcsvColumns.WriteColumns(path, layout, columns, data.RowCount, rowCodec);
            }
            CheckEveryReader(path, stream: false);
        }

        // ── Downgrade to 1.5 (K5) ──────────────────────────────────────────

        [TestCase("flat")]
        [TestCase("zoh")]
        [TestCase("delta")]
        [TestCase("delta_sparse")]
        public void Downgrade_MakesTheFixture(string rowCodec)
        {
            string path = TmpFile("v15.bcsv");
            string expected = Path.Combine(Matrix, "files", rowCodec + "_v15.bcsv");
            var report = BcsvFile.Convert(Fixture(rowCodec, "packet"), path, new BcsvConvertOptions
            {
                Target = BcsvFormat.V1_5,
                DropMetadata = true,
                WidenSmallFloats = true,
            });
            Assert.AreEqual(Data.Rows.Length, report.Rows);
            CollectionAssert.IsNotEmpty(report.Changes);
            SameFile(path, expected);

            CheckEveryReader(expected, stream: false, widened: true);
            using var reader = new BcsvReader();
            reader.Open(expected);
            Assert.AreEqual(CreationTime, reader.CreationTime);
            Assert.AreEqual(0, reader.Metadata.Count);
        }

        // ── Golden files of released versions (K4, K5) ─────────────────────

        // golden.tsv: name, rows, digests of C++, C, Python and C#: see tests/matrix/README.md
        private static readonly string[][] Digests = Tests == null ? new string[0][] :
            File.ReadAllLines(Path.Combine(Matrix, "golden.tsv")).Select(l => l.Split('\t')).ToArray();

        // One case even without golden.tsv, for SetUp to ignore: NUnit fails an empty source.
        public static IEnumerable<object[]> Releases() =>
            Digests.Where(d => d[1] != "refused").Select(d => d[0].Split('/')[0]).Distinct().DefaultIfEmpty("")
                .Select(r => new object[] { r });

        private static readonly uint[] CrcTable = Enumerable.Range(0, 256).Select(n =>
        {
            uint c = (uint)n;
            for (int bit = 0; bit < 8; bit++) c = (c >> 1) ^ (0xEDB88320 & (uint)(0 - (int)(c & 1)));
            return c;
        }).ToArray();

        private sealed class Digest
        {
            public readonly List<byte[]> Rows = new();

            public string Value()
            {
                uint crc = 0xFFFFFFFF;   // CRC-32 (IEEE, as zlib.crc32)
                foreach (var row in Rows)
                    foreach (byte b in row) crc = CrcTable[(crc ^ b) & 0xFF] ^ (crc >> 8);
                return Rows.Count.ToString(CultureInfo.InvariantCulture) + " " + (~crc).ToString("x8", CultureInfo.InvariantCulture);
            }
        }

        private static Digest Sequential(string path)
        {
            var digest = new Digest();
            using var reader = new BcsvReader();
            reader.Open(path);
            var layout = reader.Layout;
            var types = Enumerable.Range(0, layout.ColumnCount).Select(c => layout.ColumnType(c)).ToArray();
            while (reader.ReadNext()) digest.Rows.Add(Canonical(reader.Row, types));
            return digest;
        }

        private static void SameRows(Digest expected, IReadOnlyList<byte[]> actual, string what)
        {
            Assert.IsTrue(expected.Rows.Count == actual.Count, $"{what}: {actual.Count} rows, not {expected.Rows.Count}");
            for (int r = 0; r < actual.Count; r++)
                Assert.IsTrue(expected.Rows[r].SequenceEqual(actual[r]), $"{what}: row {r} differs");
        }

        [TestCaseSource(nameof(Releases))]
        public void Golden_IsReadAndConverted(string release)
        {
            var files = Digests.Where(d => d[1] != "refused" && d[0].StartsWith(release + "/", StringComparison.Ordinal)).ToList();
            CollectionAssert.IsNotEmpty(files);
            foreach (var file in files)
            {
                string name = file[0], path = Path.Combine(Golden, name);
                var sequential = Sequential(path);
                Assert.IsTrue(sequential.Value() == file[1] + " " + file[5], $"{name}: {sequential.Value()}");

                using (var data = BcsvColumns.ReadColumns(path))
                {
                    var types = Enumerable.Range(0, data.ColumnCount).Select(c => data.GetColumnType(c)).ToArray();
                    SameRows(sequential, Enumerable.Range(0, data.RowCount).Select(r => Canonical(data, r, types)).ToList(),
                             name + " by column");
                }

                using (var reader = new BcsvReader())
                {
                    reader.Open(path);
                    if (!reader.FileFlags.HasFlag(FileFlags.StreamMode))
                    {
                        var layout = reader.Layout;
                        var types = Enumerable.Range(0, layout.ColumnCount).Select(c => layout.ColumnType(c)).ToArray();
                        var rows = new List<byte[]>();
                        for (int r = 0; r < sequential.Rows.Count; r++)
                        {
                            Assert.IsTrue(reader.Read(r), $"{name}: {reader.ErrorMessage}");
                            rows.Add(Canonical(reader.Row, types));
                        }
                        SameRows(sequential, rows, name + " by index");
                    }
                }

                foreach (var target in new[] { BcsvFormat.V1_5, BcsvFormat.V1_6 })
                {
                    string output = TmpFile("converted.bcsv");
                    var report = BcsvFile.Convert(path, output, new BcsvConvertOptions { Target = target, Overwrite = true });
                    Assert.AreEqual(sequential.Rows.Count, report.Rows);
                    SameRows(sequential, Sequential(output).Rows, $"{name} to {target}");
                }
            }
        }

        [Test]
        public void Golden_Of10And11_IsRefused()
        {
            var refused = Digests.Where(d => d[1] == "refused").ToList();
            CollectionAssert.IsNotEmpty(refused);
            foreach (var file in refused)
            {
                using var reader = new BcsvReader();
                Assert.IsFalse(reader.TryOpen(Path.Combine(Golden, file[0])), file[0]);
                StringAssert.IsMatch(@"1\.[01]", reader.ErrorMessage);
                Assert.Throws<BcsvException>(() =>
                    BcsvFile.Convert(Path.Combine(Golden, file[0]), TmpFile("x.bcsv"), new BcsvConvertOptions { Target = BcsvFormat.V1_5 }));
            }
        }
    }
}
