// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System.Runtime.InteropServices;
using Xunit;

namespace Bcsv.Tests;

/// <summary>xUnit test suite for the BCSV C# bindings.</summary>
public class BcsvTests : IDisposable
{
    private readonly string _tmpDir;

    public BcsvTests()
    {
        _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_csharp_tests_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(_tmpDir);
    }

    public void Dispose()
    {
        if (Directory.Exists(_tmpDir))
            Directory.Delete(_tmpDir, recursive: true);
    }

    private string TmpFile(string name) => Path.Combine(_tmpDir, name);

    // ════════════════════════════════════════════════════════════════════
    // Version API
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Version_ReturnsNonEmpty()
    {
        var v = BcsvVersion.Version;
        Assert.False(string.IsNullOrEmpty(v));
        Assert.Contains('.', v);
    }

    [Fact]
    public void Version_ComponentsAreNonNegative()
    {
        Assert.True(BcsvVersion.Major >= 0);
        Assert.True(BcsvVersion.Minor >= 0);
        Assert.True(BcsvVersion.Patch >= 0);
    }

    // ════════════════════════════════════════════════════════════════════
    // Layout
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Layout_CreateEmpty()
    {
        using var layout = new BcsvLayout();
        Assert.Equal(0, layout.ColumnCount);
    }

    [Fact]
    public void Layout_AddColumns()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("temp", ColumnType.Float)
              .AddColumn("id", ColumnType.Int32)
              .AddColumn("name", ColumnType.String);

        Assert.Equal(3, layout.ColumnCount);
        Assert.Equal("temp", layout.ColumnName(0));
        Assert.Equal(ColumnType.Float, layout.ColumnType(0));
        Assert.Equal("id", layout.ColumnName(1));
        Assert.Equal(ColumnType.Int32, layout.ColumnType(1));
        Assert.Equal("name", layout.ColumnName(2));
        Assert.Equal(ColumnType.String, layout.ColumnType(2));
    }

    [Fact]
    public void Layout_HasColumn()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("alpha", ColumnType.Double);
        Assert.True(layout.HasColumn("alpha"));
        Assert.False(layout.HasColumn("beta"));
    }

    [Fact]
    public void Layout_ColumnIndex()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Double)
              .AddColumn("y", ColumnType.Double)
              .AddColumn("z", ColumnType.Double);

        Assert.Equal(0, layout.ColumnIndex("x"));
        Assert.Equal(1, layout.ColumnIndex("y"));
        Assert.Equal(2, layout.ColumnIndex("z"));
    }

    [Fact]
    public void Layout_RemoveColumn()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("a", ColumnType.Int32)
              .AddColumn("b", ColumnType.Int32)
              .AddColumn("c", ColumnType.Int32);

        layout.RemoveColumn(1);
        Assert.Equal(2, layout.ColumnCount);
        Assert.Equal("a", layout.ColumnName(0));
        Assert.Equal("c", layout.ColumnName(1));
    }

    [Fact]
    public void Layout_Clone()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Double);

        using var clone = layout.Clone();
        Assert.Equal(1, clone.ColumnCount);
        Assert.Equal("x", clone.ColumnName(0));
        Assert.True(layout.IsCompatible(clone));
    }

    [Fact]
    public void Layout_IReadOnlyList()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("a", ColumnType.Bool)
              .AddColumn("b", ColumnType.String);

        IReadOnlyList<ColumnDefinition> cols = layout;
        Assert.Equal(2, cols.Count);
        Assert.Equal("a", cols[0].Name);
        Assert.Equal(ColumnType.Bool, cols[0].Type);
        Assert.Equal(0, cols[0].Index);
    }

    [Fact]
    public void Layout_Enumerable()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Float)
              .AddColumn("y", ColumnType.Float);

        var names = layout.Select(c => c.Name).ToList();
        Assert.Equal(new[] { "x", "y" }, names);
    }

    [Fact]
    public void Layout_ToString()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("val", ColumnType.Int32);
        var s = layout.ToString();
        Assert.False(string.IsNullOrEmpty(s));
    }

    // ════════════════════════════════════════════════════════════════════
    // Writer + Reader Round-Trip
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void WriteRead_AllTypes_RoundTrip()
    {
        var path = TmpFile("all_types.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("b", ColumnType.Bool)
              .AddColumn("u8", ColumnType.UInt8)
              .AddColumn("u16", ColumnType.UInt16)
              .AddColumn("u32", ColumnType.UInt32)
              .AddColumn("u64", ColumnType.UInt64)
              .AddColumn("i8", ColumnType.Int8)
              .AddColumn("i16", ColumnType.Int16)
              .AddColumn("i32", ColumnType.Int32)
              .AddColumn("i64", ColumnType.Int64)
              .AddColumn("f", ColumnType.Float)
              .AddColumn("d", ColumnType.Double)
              .AddColumn("s", ColumnType.String);

        // Write
        using (var writer = new BcsvWriter(layout, "delta"))
        {
            writer.Open(path);
            for (int i = 0; i < 100; i++)
            {
                var row = writer.Row;
                row.SetBool(0, i % 2 == 0);
                row.SetUInt8(1, (byte)(i & 0xFF));
                row.SetUInt16(2, (ushort)i);
                row.SetUInt32(3, (uint)i * 10);
                row.SetUInt64(4, (ulong)i * 100);
                row.SetInt8(5, (sbyte)(i - 50));
                row.SetInt16(6, (short)(i - 500));
                row.SetInt32(7, i * 1000);
                row.SetInt64(8, (long)i * 10000);
                row.SetFloat(9, i * 1.5f);
                row.SetDouble(10, i * 2.5);
                row.SetString(11, $"row_{i}");
                writer.WriteRow();
            }
        }

        // Read + verify
        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(100, reader.RowCount);
        Assert.Equal(12, reader.Layout.ColumnCount);

        int rowIdx = 0;
        foreach (var row in reader)
        {
            int i = rowIdx;
            Assert.Equal(i % 2 == 0, row.GetBool(0));
            Assert.Equal((byte)(i & 0xFF), row.GetUInt8(1));
            Assert.Equal((ushort)i, row.GetUInt16(2));
            Assert.Equal((uint)i * 10, row.GetUInt32(3));
            Assert.Equal((ulong)i * 100, row.GetUInt64(4));
            Assert.Equal((sbyte)(i - 50), row.GetInt8(5));
            Assert.Equal((short)(i - 500), row.GetInt16(6));
            Assert.Equal(i * 1000, row.GetInt32(7));
            Assert.Equal((long)i * 10000, row.GetInt64(8));
            Assert.Equal(i * 1.5f, row.GetFloat(9));
            Assert.Equal(i * 2.5, row.GetDouble(10));
            Assert.Equal($"row_{i}", row.GetString(11));
            rowIdx++;
        }
        Assert.Equal(100, rowIdx);
    }

    [Theory]
    [InlineData("flat")]
    [InlineData("zoh")]
    [InlineData("delta")]
    [InlineData("delta_sparse")]
    public void WriteRead_AllCodecs(string codec)
    {
        var path = TmpFile($"codec_{codec}.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Double)
              .AddColumn("y", ColumnType.Int32);

        using (var writer = new BcsvWriter(layout, codec))
        {
            writer.Open(path, flags: codec == "flat" ? FileFlags.None : FileFlags.BatchCompress);
            for (int i = 0; i < 50; i++)
            {
                writer.Row.SetDouble(0, i * 0.1);
                writer.Row.SetInt32(1, i);
                writer.WriteRow();
            }

            // Assert the codec actually took effect, not merely that the data
            // survives. Every codec round-trips correctly, so a writer silently
            // substituting a different one is invisible to a read-back check —
            // which is how "flat" spent several releases producing delta files
            // (bcsv_writer_create took Writer<Layout>'s default template
            // argument). Only the header distinguishes them.
            AssertRowCodec(writer.FileFlags, codec);
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(50, reader.RowCount);

        int count = 0;
        while (reader.ReadNext())
        {
            Assert.Equal(count * 0.1, reader.Row.GetDouble(0), 5);
            Assert.Equal(count, reader.Row.GetInt32(1));
            count++;
        }
        Assert.Equal(50, count);
    }

    [Fact]
    public void WriteRead_EmptyFile()
    {
        var path = TmpFile("empty.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            // Write zero rows
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(0, reader.RowCount);
        Assert.False(reader.ReadNext());
    }

    [Fact]
    public void WriteRead_SingleRow()
    {
        var path = TmpFile("single.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("v", ColumnType.Double);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            writer.Row.SetDouble(0, 42.0);
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(1, reader.RowCount);
        Assert.True(reader.ReadNext());
        Assert.Equal(42.0, reader.Row.GetDouble(0));
        Assert.False(reader.ReadNext());
    }

    [Fact]
    public void Writer_IsOpenCloseState()
    {
        var path = TmpFile("state.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);

        using var writer = new BcsvWriter(layout);
        Assert.False(writer.IsOpen);
        writer.Open(path);
        Assert.True(writer.IsOpen);
        writer.Close();
        Assert.False(writer.IsOpen);
    }

    [Fact]
    public void Writer_RowCount()
    {
        var path = TmpFile("rowcount.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);

        using var writer = new BcsvWriter(layout);
        writer.Open(path);
        Assert.Equal(0, writer.RowCount);
        writer.Row.SetInt32(0, 1);
        writer.WriteRow();
        Assert.Equal(1, writer.RowCount);
        writer.Row.SetInt32(0, 2);
        writer.WriteRow();
        Assert.Equal(2, writer.RowCount);
    }

    // ════════════════════════════════════════════════════════════════════
    // Row — generic Get/Set
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Row_GenericGetSet()
    {
        var path = TmpFile("generic.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("i", ColumnType.Int32)
              .AddColumn("d", ColumnType.Double)
              .AddColumn("s", ColumnType.String);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            writer.Row.Set(0, 42);
            writer.Row.Set(1, 3.14);
            writer.Row.Set(2, "hello");
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Assert.Equal(42, reader.Row.Get<int>(0));
        Assert.Equal(3.14, reader.Row.Get<double>(1));
        Assert.Equal("hello", reader.Row.Get<string>(2));
    }

    // ════════════════════════════════════════════════════════════════════
    // Row — Array (vectorized) access
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Row_ArrayAccess_Doubles()
    {
        var path = TmpFile("array_doubles.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Double)
              .AddColumn("y", ColumnType.Double)
              .AddColumn("z", ColumnType.Double);

        var srcVec = new double[] { 1.0, 2.0, 3.0 };

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            writer.Row.SetDoubles(0, srcVec);
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());

        var dstVec = new double[3];
        reader.Row.GetDoubles(0, dstVec);
        Assert.Equal(srcVec, dstVec);
    }

    [Fact]
    public void Row_ArrayAccess_Floats()
    {
        var path = TmpFile("array_floats.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("a", ColumnType.Float)
              .AddColumn("b", ColumnType.Float);

        var srcVec = new float[] { 1.5f, 2.5f };

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            writer.Row.SetFloats(0, srcVec);
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());

        var dstVec = new float[2];
        reader.Row.GetFloats(0, dstVec);
        Assert.Equal(srcVec, dstVec);
    }

    // ════════════════════════════════════════════════════════════════════
    // Random Access (ReaderDirectAccess)
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Reader_RandomAccess()
    {
        var path = TmpFile("random.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("idx", ColumnType.Int32);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            for (int i = 0; i < 100; i++)
            {
                writer.Row.SetInt32(0, i);
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(100, reader.RowCount);

        // Read in reverse order
        for (int i = 99; i >= 0; i--)
        {
            Assert.True(reader.Read(i));
            Assert.Equal(i, reader.Row.GetInt32(0));
        }
    }

    // ════════════════════════════════════════════════════════════════════
    // Sampler (filter + projection)
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Sampler_FilterAndProject()
    {
        var path = TmpFile("sampler.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32)
              .AddColumn("value", ColumnType.Double)
              .AddColumn("label", ColumnType.String);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            for (int i = 0; i < 100; i++)
            {
                writer.Row.SetInt32(0, i);
                writer.Row.SetDouble(1, i * 0.5);
                writer.Row.SetString(2, $"item_{i}");
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path);

        using var sampler = new BcsvSampler(reader);
        sampler.SetConditional("X[0][0] >= 50");     // id >= 50
        sampler.SetSelection("X[0][0], X[0][1]");    // id, value

        int count = 0;
        foreach (var row in sampler)
        {
            int id = row.GetInt32(0);
            Assert.True(id >= 50);
            count++;
        }
        Assert.Equal(50, count);
    }

    // ════════════════════════════════════════════════════════════════════
    // CSV Reader + Writer
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void CsvRoundTrip()
    {
        var csvPath = TmpFile("test.csv");
        var bcsvPath = TmpFile("test.bcsv");
        var csvOutPath = TmpFile("test_out.csv");

        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32)
              .AddColumn("value", ColumnType.Double)
              .AddColumn("name", ColumnType.String);

        // Write CSV
        using (var csvWriter = new BcsvCsvWriter(layout))
        {
            csvWriter.Open(csvPath);
            for (int i = 0; i < 10; i++)
            {
                csvWriter.Row.SetInt32(0, i);
                csvWriter.Row.SetDouble(1, i * 1.1);
                csvWriter.Row.SetString(2, $"item{i}");
                csvWriter.WriteRow();
            }
        }

        // Read CSV → write BCSV
        using (var csvReader = new BcsvCsvReader(layout))
        {
            csvReader.Open(csvPath);
            using var writer = new BcsvWriter(layout);
            writer.Open(bcsvPath);
            foreach (var row in csvReader)
            {
                writer.Write(row);
            }
        }

        // Verify BCSV
        using var reader = new BcsvReader();
        reader.Open(bcsvPath);
        Assert.Equal(10, reader.RowCount);

        int idx = 0;
        while (reader.ReadNext())
        {
            Assert.Equal(idx, reader.Row.GetInt32(0));
            Assert.Equal(idx * 1.1, reader.Row.GetDouble(1), 5);
            Assert.Equal($"item{idx}", reader.Row.GetString(2));
            idx++;
        }
    }

    // ════════════════════════════════════════════════════════════════════
    // Columnar Bulk I/O
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void Columnar_WriteRead_RoundTrip()
    {
        var path = TmpFile("columnar.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32)
              .AddColumn("value", ColumnType.Double)
              .AddColumn("label", ColumnType.String);

        int numRows = 1000;
        var ids = new int[numRows];
        var values = new double[numRows];
        var labels = new string[numRows];
        for (int i = 0; i < numRows; i++)
        {
            ids[i] = i;
            values[i] = i * 0.01;
            labels[i] = $"row_{i}";
        }

        // Write columnar
        var columns = new Dictionary<int, Array>
        {
            { 0, ids },
            { 1, values },
            { 2, labels }
        };
        BcsvColumns.WriteColumns(path, layout, columns, numRows);

        // Read columnar
        using var data = BcsvColumns.ReadColumns(path);
        Assert.Equal(numRows, data.RowCount);
        Assert.Equal(3, data.ColumnCount);

        var readIds = data.GetColumn<int>(0);
        var readValues = data.GetColumn<double>(1);
        var readLabels = data.GetStringColumn(2);

        Assert.Equal(numRows, readIds.Length);
        for (int i = 0; i < numRows; i++)
        {
            Assert.Equal(ids[i], readIds[i]);
            Assert.Equal(values[i], readValues[i], 10);
            Assert.Equal(labels[i], readLabels[i]);
        }
    }

    [Fact]
    public void ReadColumns_StringWithANul_KeepsEveryValueInItsRow()
    {
        // From the C++ writer, because C# cannot write a NUL: "a\0b", "x\xFFy", "z".
        var path = TmpFile("nul.bcsv");
        File.WriteAllBytes(path, Convert.FromBase64String(
            "QkNTVsu7NWsAAAAAAQUcARAAAQAAAAEACwEAc1BLQ1QAAAAAAAAAAKQov7g4YAEDAGEAYjhgAQMAeP95KEAB" +
            "AQB6/P///wFgSKlKlPnCQUJJRFgcAAAAAAAAAAAAAAAAAAAARUlEWCwAAAADAAAAAAAAALasVpcMVSuv"));

        using var data = BcsvColumns.ReadColumns(path);
        Assert.Equal(new[] { "a", "x\uFFFDy", "z" }, data.GetStringColumn(0));
    }

    // 1.5.25: ReadColumns returns the rows the packets hold, not the footer's
    // count - a stream-mode file has no footer (it used to return 0 rows).
    [Theory]
    [InlineData(0)]
    [InlineData(1)]
    public void Columnar_StreamFileReadsEveryRow(int compression)
    {
        var path = TmpFile($"columnar_stream_{compression}.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int64).AddColumn("label", ColumnType.String);
        int numRows = 5000;   // the probe reads past the footer's count in growing chunks
        var ids = new long[numRows];
        var labels = new string[numRows];
        for (int i = 0; i < numRows; i++) { ids[i] = i; labels[i] = $"l{i / 10}"; }
        BcsvColumns.WriteColumns(path, layout,
            new Dictionary<int, Array> { { 0, ids }, { 1, labels } }, numRows,
            compression: compression, flags: FileFlags.StreamMode);

        using var data = BcsvColumns.ReadColumns(path);
        Assert.Equal(numRows, data.RowCount);
        Assert.Equal(ids, data.GetColumn<long>(0));
        Assert.Equal(labels, data.GetStringColumn(1));
    }

    // A file cut inside a packet (its writer never closed it) is read like any
    // other, up to its last complete row. Up to 1.5.27: BcsvException.
    [Theory]
    [InlineData(FileFlags.BatchCompress, 1)]
    [InlineData(FileFlags.None, 1)]
    [InlineData(FileFlags.None, 0)]
    [InlineData(FileFlags.StreamMode, 1)]
    [InlineData(FileFlags.StreamMode, 0)]
    public void InterruptedFile_IsReadWithoutError(FileFlags flags, int compression)
    {
        var path = TmpFile("columnar_cut.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int64).AddColumn("h", ColumnType.UInt64);
        int numRows = 40000;
        var ids = new long[numRows];
        var hs = new ulong[numRows];
        for (int i = 0; i < numRows; i++) { ids[i] = i; hs[i] = unchecked((ulong)i * 0x9E3779B97F4A7C15UL); }
        BcsvColumns.WriteColumns(path, layout,
            new Dictionary<int, Array> { { 0, ids }, { 1, hs } }, numRows, rowCodec: "flat", compression: compression, flags: flags);
        var bytes = File.ReadAllBytes(path);
        foreach (int permille in new[] { 20, 300, 667, 970 })
        {
            File.WriteAllBytes(path, bytes[..(int)((long)bytes.Length * permille / 1000)]);

            using var reader = new BcsvReader();
            Assert.True(reader.TryOpen(path), reader.ErrorMessage);
            int count = 0;
            while (reader.ReadNext()) Assert.Equal(count++, reader.Row.GetInt64(0));
            Assert.Equal("", reader.ErrorMessage);
            Assert.Equal(count, reader.RowCount);
            // The batch file is a single packet, one compressed block: cut, it has no rows.
            if (flags == FileFlags.BatchCompress) Assert.Equal(0, count);
            else Assert.InRange(count, 1, numRows - 1);
            reader.Close();

            using var data = BcsvColumns.ReadColumns(path);
            Assert.Equal(ids[..count], data.GetColumn<long>(0));
            Assert.Equal(hs[..count], data.GetColumn<ulong>(1));
        }
    }

    // The last packet is all there but wrong: an error, with and without a footer.
    [Theory]
    [InlineData(FileFlags.BatchCompress)]
    [InlineData(FileFlags.None)]
    public void DamagedLastPacket_IsAnError(FileFlags flags)
    {
        var path = TmpFile("damaged_last.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int64);
        var ids = new long[1000];
        for (int i = 0; i < ids.Length; i++) ids[i] = i;
        BcsvColumns.WriteColumns(path, layout, new Dictionary<int, Array> { { 0, ids } }, ids.Length, flags: flags);
        var bytes = File.ReadAllBytes(path);
        const int footerSize = 28 + 16;   // one packet
        bytes[bytes.Length - footerSize - 2] ^= 0x55;
        foreach (int size in new[] { bytes.Length, bytes.Length - footerSize })
        {
            File.WriteAllBytes(path, bytes[..size]);
            Assert.Throws<BcsvException>(() => BcsvColumns.ReadColumns(path));
            using var reader = new BcsvReader();
            if (reader.TryOpen(path)) Assert.Throws<BcsvException>(() => { while (reader.ReadNext()) { } });
            Assert.NotEqual("", reader.ErrorMessage);
        }
    }

    [Fact]
    public void Columnar_NumericOnly()
    {
        var path = TmpFile("columnar_numeric.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Float)
              .AddColumn("y", ColumnType.Float)
              .AddColumn("z", ColumnType.Float);

        int numRows = 500;
        var x = new float[numRows];
        var y = new float[numRows];
        var z = new float[numRows];
        for (int i = 0; i < numRows; i++)
        {
            x[i] = i * 0.1f; y[i] = i * 0.2f; z[i] = i * 0.3f;
        }

        BcsvColumns.WriteColumns(path, layout,
            new Dictionary<int, Array> { { 0, x }, { 1, y }, { 2, z } }, numRows);

        using var data = BcsvColumns.ReadColumns(path);
        Assert.Equal(numRows, data.RowCount);
        var rx = data.GetColumn<float>(0);
        var ry = data.GetColumn<float>(1);
        var rz = data.GetColumn<float>(2);
        for (int i = 0; i < numRows; i++)
        {
            Assert.Equal(x[i], rx[i]);
            Assert.Equal(y[i], ry[i]);
            Assert.Equal(z[i], rz[i]);
        }
    }

    // ════════════════════════════════════════════════════════════════════
    // Edge Cases
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void EmptyString_RoundTrip()
    {
        var path = TmpFile("empty_strings.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("s", ColumnType.String);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            writer.Row.SetString(0, "");
            writer.WriteRow();
            writer.Row.SetString(0, "notempty");
            writer.WriteRow();
            writer.Row.SetString(0, "");
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Assert.Equal("", reader.Row.GetString(0));
        Assert.True(reader.ReadNext());
        Assert.Equal("notempty", reader.Row.GetString(0));
        Assert.True(reader.ReadNext());
        Assert.Equal("", reader.Row.GetString(0));
    }

    [Fact]
    public void UnicodeString_RoundTrip()
    {
        var path = TmpFile("unicode.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("s", ColumnType.String);

        var testStrings = new[] { "Hello", "Ωmega", "日本語", "🎉🚀", "café" };

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            foreach (var s in testStrings)
            {
                writer.Row.SetString(0, s);
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        int i = 0;
        while (reader.ReadNext())
        {
            Assert.Equal(testStrings[i], reader.Row.GetString(0));
            i++;
        }
        Assert.Equal(testStrings.Length, i);
    }

    [Fact]
    public void LargeFile_MultiRow()
    {
        var path = TmpFile("large.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Double);

        int numRows = 10_000;
        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            for (int i = 0; i < numRows; i++)
            {
                writer.Row.SetDouble(0, i * 0.001);
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(numRows, reader.RowCount);

        int count = 0;
        foreach (var row in reader)
        {
            Assert.Equal(count * 0.001, row.GetDouble(0), 8);
            count++;
        }
        Assert.Equal(numRows, count);
    }

    [Fact]
    public void Reader_FileNotFound_Throws()
    {
        using var reader = new BcsvReader();
        Assert.Throws<BcsvException>(() => reader.Open("/nonexistent/path.bcsv"));
    }

    /// <summary>Asserts that a header's row-codec bits say what was asked for.</summary>
    private static void AssertRowCodec(FileFlags flags, string codec)
    {
        var expected = codec switch
        {
            "flat"         => FileFlags.None,
            "zoh"          => FileFlags.ZeroOrderHold,
            "delta"        => FileFlags.DeltaEncoding,
            "delta_sparse" => FileFlags.DeltaSparse,
            _ => throw new ArgumentOutOfRangeException(nameof(codec), codec, "unknown codec"),
        };
        Assert.Equal(expected, flags & (FileFlags.ZeroOrderHold | FileFlags.DeltaEncoding | FileFlags.DeltaSparse));
    }

    /// <summary>
    /// The row-codec bits of <c>Open</c>'s flags argument are discarded and set
    /// from the constructor's codec instead, so that a header cannot claim a
    /// codec the rows were not written with. That is deliberate; what it was not,
    /// before 1.5.17, was observable — the only way to find out what a file
    /// carried was to close it and reopen it.
    /// </summary>
    [Fact]
    public void Writer_ReportsTheFlagsItActuallyWrote_NotTheOnesRequested()
    {
        var path = TmpFile("writer_flags.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);

        using (var writer = new BcsvWriter(layout, "zoh"))
        {
            // Ask for the delta bit, with a zoh writer. It cannot be honoured.
            writer.Open(path, flags: FileFlags.BatchCompress | FileFlags.DeltaEncoding);
            writer.Row.SetInt32(0, 1);
            writer.WriteRow();

            Assert.True(writer.FileFlags.HasFlag(FileFlags.ZeroOrderHold));
            Assert.False(writer.FileFlags.HasFlag(FileFlags.DeltaEncoding));

            // The bits that are the caller's to set do survive.
            Assert.True(writer.FileFlags.HasFlag(FileFlags.BatchCompress));
        }

        // And what the writer reported is what a reader finds in the file.
        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.FileFlags.HasFlag(FileFlags.ZeroOrderHold));
        Assert.False(reader.FileFlags.HasFlag(FileFlags.DeltaEncoding));
    }

    [Theory]
    [InlineData("flat")]
    [InlineData("zoh")]
    [InlineData("delta")]
    [InlineData("delta_sparse")]
    public void SmallFloats_RoundTrip(string rowCodec)
    {
        var path = TmpFile("small_floats.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("h", ColumnType.Float16);
        layout.AddColumn("a", ColumnType.Float8E4M3);
        layout.AddColumn("b", ColumnType.Float8E5M2);
        using (var writer = new BcsvWriter(layout, rowCodec))
        {
            writer.Open(path);
            writer.Row.SetFloat16(0, 0.1f);
            writer.Row.SetFloat8(1, 3.25f);
            writer.Row.SetFloat8(2, -0.25f);
            writer.WriteRow();
            writer.Row.SetFloat16(0, 1e6f);
            writer.Row.SetFloat8(1, 1e6f);
            writer.Row.SetFloat8(2, 1e6f);
            writer.WriteRow();
        }
        using (var reader = new BcsvReader())
        {
            reader.Open(path);
            Assert.Equal(ColumnType.Float8E4M3, reader.Layout.ColumnType(1));
            Assert.True(reader.ReadNext());
            Assert.Equal(0.0999755859375f, reader.Row.GetFloat16(0));
            Assert.Equal(3.25f, reader.Row.GetFloat8(1));
            Assert.Equal(-0.25f, reader.Row.GetFloat8(2));
            Assert.Equal(3.25, reader.Row.GetDouble(1));
            Assert.Throws<BcsvException>(() => reader.Row.GetFloat(0));
            Assert.Throws<BcsvException>(() => reader.Row.GetFloat8(0));
            Assert.Throws<BcsvException>(() => reader.Row.GetFloat16(1));
            Assert.True(reader.ReadNext());
            Assert.Equal(float.PositiveInfinity, reader.Row.GetFloat16(0));
            Assert.Equal(float.NaN, reader.Row.GetFloat8(1));
            Assert.Equal(float.PositiveInfinity, reader.Row.GetFloat8(2));
        }

        // Columns are the raw bits.
        using var data = BcsvColumns.ReadColumns(path);
        Assert.Equal(new ushort[] { 0x2E66, 0x7C00 }, data.GetColumn<ushort>(0));
        Assert.Equal(new byte[] { 0x45, 0x7F }, data.GetColumn<byte>(1));
        Assert.Equal(new byte[] { 0xB4, 0x7C }, data.GetColumn<byte>(2));
        var copy = TmpFile("small_floats_copy.bcsv");
        BcsvColumns.WriteColumns(copy, layout, new Dictionary<int, Array>
        {
            [0] = data.GetColumn<ushort>(0), [1] = data.GetColumn<byte>(1), [2] = data.GetColumn<byte>(2)
        }, 2);
        using var again = BcsvColumns.ReadColumns(copy);
        Assert.Equal(data.GetColumn<ushort>(0), again.GetColumn<ushort>(0));
        Assert.Equal(data.GetColumn<byte>(1), again.GetColumn<byte>(1));
    }

    [Fact]
    public void UnknownColumnType_IsRefused()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        Assert.Throws<BcsvException>(() => layout.AddColumn("y", (ColumnType)15));
        Assert.Throws<BcsvException>(() => layout.SetColumnType(0, (ColumnType)15));
        Assert.Equal(1, layout.ColumnCount);
        Assert.Equal(ColumnType.Int32, layout.ColumnType(0));
    }

    [Fact]
    public void Zstd_RoundTrip()
    {
        var path = TmpFile("zstd.bcsv");
        const FileFlags zstd = FileFlags.BatchCompress | FileFlags.ZstdCompress;
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        using (var writer = new BcsvWriter(layout))
        {
            Assert.Throws<BcsvException>(() => writer.Open(path, compression: 0, flags: zstd));
            Assert.False(File.Exists(path));
            writer.Open(path, compression: 3, flags: zstd);
            for (int i = 0; i < 1000; i++)
            {
                writer.Row.SetInt32(0, i * 7);
                writer.WriteRow();
            }
        }
        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(zstd | FileFlags.DeltaEncoding, reader.FileFlags);
        for (int i = 0; i < 1000; i++)
        {
            Assert.True(reader.ReadNext());
            Assert.Equal(i * 7, reader.Row.GetInt32(0));
        }
        Assert.False(reader.ReadNext());
    }

    /// <summary>
    /// An unrecognised codec name used to fall through to delta, so a typo
    /// recorded in a codec nobody asked for. pybcsv has always rejected one;
    /// this makes the two bindings agree.
    /// </summary>
    [Theory]
    [InlineData("Delta")]   // right codec, wrong case
    [InlineData("zho")]     // transposed
    [InlineData("")]
    public void Writer_RefusesAnUnknownRowCodec(string codec)
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        Assert.Throws<ArgumentException>(() => new BcsvWriter(layout, codec));
    }

    [Fact]
    public void Reader_FileFlags()
    {
        var path = TmpFile("flags.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);

        using (var writer = new BcsvWriter(layout, "delta"))
        {
            writer.Open(path, flags: FileFlags.BatchCompress);
            writer.Row.SetInt32(0, 1);
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        var flags = reader.FileFlags;
        Assert.True(flags.HasFlag(FileFlags.BatchCompress));
        Assert.True(flags.HasFlag(FileFlags.DeltaEncoding));
    }

    // ════════════════════════════════════════════════════════════════════
    // Cross-language interop — write with C# CLI, read with C# API
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void WriteRead_MixedTypes_1000Rows()
    {
        var path = TmpFile("mixed_1k.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("timestamp", ColumnType.Int64)
              .AddColumn("temperature", ColumnType.Float)
              .AddColumn("humidity", ColumnType.Double)
              .AddColumn("sensor_id", ColumnType.UInt16)
              .AddColumn("active", ColumnType.Bool)
              .AddColumn("label", ColumnType.String);

        int numRows = 1000;
        using (var writer = new BcsvWriter(layout, "delta"))
        {
            writer.Open(path);
            for (int i = 0; i < numRows; i++)
            {
                writer.Row.SetInt64(0, 1000000 + i);
                writer.Row.SetFloat(1, 20.0f + i * 0.1f);
                writer.Row.SetDouble(2, 50.0 + i * 0.05);
                writer.Row.SetUInt16(3, (ushort)(i % 100));
                writer.Row.SetBool(4, i % 3 == 0);
                writer.Row.SetString(5, $"sensor_{i % 10}");
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(numRows, reader.RowCount);

        int count = 0;
        while (reader.ReadNext())
        {
            int i = count;
            Assert.Equal(1000000 + i, reader.Row.GetInt64(0));
            Assert.Equal(20.0f + i * 0.1f, reader.Row.GetFloat(1), 3);
            Assert.Equal(50.0 + i * 0.05, reader.Row.GetDouble(2), 6);
            Assert.Equal((ushort)(i % 100), reader.Row.GetUInt16(3));
            Assert.Equal(i % 3 == 0, reader.Row.GetBool(4));
            Assert.Equal($"sensor_{i % 10}", reader.Row.GetString(5));
            count++;
        }
        Assert.Equal(numRows, count);
    }

    [Fact]
    public void Row_ToString()
    {
        var path = TmpFile("tostring.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);

        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            writer.Row.SetInt32(0, 42);
            writer.WriteRow();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        var s = reader.Row.ToString();
        Assert.False(string.IsNullOrEmpty(s));
    }

    [Fact]
    public void Row_Clear()
    {
        var path = TmpFile("clear.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32)
              .AddColumn("s", ColumnType.String);

        using var writer = new BcsvWriter(layout);
        writer.Open(path);

        writer.Row.SetInt32(0, 42);
        writer.Row.SetString(1, "hello");
        writer.Row.Clear();

        // After clear, values should be defaults
        Assert.Equal(0, writer.Row.GetInt32(0));
        Assert.Equal("", writer.Row.GetString(1));
    }

    // ════════════════════════════════════════════════════════════════════
    // ReadBatch — Bulk Row Read
    // ════════════════════════════════════════════════════════════════════
    [Fact]
    public void ReadBatch_MixedTypes()
    {
        var path = TmpFile("readbatch.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32)
              .AddColumn("value", ColumnType.Double)
              .AddColumn("name", ColumnType.String);

        int total = 100;
        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            for (int i = 0; i < total; i++)
            {
                writer.Row.SetInt32(0, i);
                writer.Row.SetDouble(1, i * 1.5);
                writer.Row.SetString(2, $"item_{i:D3}");
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path, rebuildFooter: true);

        // First batch
        using var b1 = reader.ReadBatch(30);
        Assert.NotNull(b1);
        Assert.Equal(30, b1!.RowCount);
        var ids = b1.GetColumn<int>(0);
        Assert.Equal(0, ids[0]);
        Assert.Equal(29, ids[29]);
        var names = b1.GetStringColumn(2);
        Assert.Equal("item_000", names[0]);
        Assert.Equal("item_029", names[29]);

        // Second batch
        using var b2 = reader.ReadBatch(50);
        Assert.NotNull(b2);
        Assert.Equal(50, b2!.RowCount);
        Assert.Equal(30, b2.GetColumn<int>(0)[0]);

        // Third batch (partial — 20 remain)
        using var b3 = reader.ReadBatch(100);
        Assert.NotNull(b3);
        Assert.Equal(20, b3!.RowCount);
        Assert.Equal(80, b3.GetColumn<int>(0)[0]);

        // EOF
        var b4 = reader.ReadBatch(10);
        Assert.Null(b4);
    }

    [Fact]
    public void Columnar_StringWrite_NoLeak()
    {
        // Verifies that the GCHandle leak fix works correctly
        // by writing strings through the columnar API multiple times
        var path = TmpFile("string_leak.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Double)
              .AddColumn("label", ColumnType.String);

        var xData = new double[200];
        var labels = new string[200];
        for (int i = 0; i < 200; i++)
        {
            xData[i] = i * 0.1;
            labels[i] = $"label_{i}_with_some_longer_text";
        }

        // Write and read back multiple times to stress test
        for (int round = 0; round < 3; round++)
        {
            BcsvColumns.WriteColumns(path, layout,
                new Dictionary<int, Array> { [0] = xData, [1] = labels }, 200,
                compression: 1, overwrite: true);

            using var data = BcsvColumns.ReadColumns(path);
            Assert.Equal(200, data.RowCount);
            var readLabels = data.GetStringColumn(1);
            for (int i = 0; i < 200; i++)
                Assert.Equal(labels[i], readLabels[i]);
        }
    }

    // ── Cycle 3: Finalizer & Dispose safety ─────────────────────────────

    [Fact]
    public void Layout_Finalizer_Prevents_Leak()
    {
        WeakReference CreateAndAbandon()
        {
            var layout = new BcsvLayout();
            layout.AddColumn("test", ColumnType.Int32);
            return new WeakReference(layout);
        }
        var weakRef = CreateAndAbandon();
        GC.Collect();
        GC.WaitForPendingFinalizers();
        GC.Collect();
        Assert.False(weakRef.IsAlive);
    }

    [Fact]
    public void Reader_DoubleDispose_NoThrow()
    {
        var reader = new BcsvReader();
        reader.Dispose();
        reader.Dispose(); // must not throw
    }

    [Fact]
    public void Writer_DoubleDispose_NoThrow()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var writer = new BcsvWriter(layout);
        writer.Dispose();
        writer.Dispose();
    }

    [Fact]
    public void Layout_DoubleDispose_NoThrow()
    {
        var layout = new BcsvLayout();
        layout.Dispose();
        layout.Dispose();
    }

    [Fact]
    public void Sampler_DoubleDispose_NoThrow()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var path = TmpFile("sampler_dd.bcsv");
        using var writer = new BcsvWriter(layout);
        writer.Open(path, true);
        writer.Row.SetInt32(0, 1);
        writer.WriteRow();
        writer.Close();
        using var reader = new BcsvReader();
        reader.Open(path);
        var sampler = new BcsvSampler(reader);
        sampler.Dispose();
        sampler.Dispose();
    }

    [Fact]
    public void CsvReader_DoubleDispose_NoThrow()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var csvReader = new BcsvCsvReader(layout);
        csvReader.Dispose();
        csvReader.Dispose();
    }

    [Fact]
    public void CsvWriter_DoubleDispose_NoThrow()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var csvWriter = new BcsvCsvWriter(layout);
        csvWriter.Dispose();
        csvWriter.Dispose();
    }

    [Fact]
    public void Layout_NonOwning_DoubleDispose_NoThrow()
    {
        using var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var path = TmpFile("nonowning.bcsv");
        using var writer = new BcsvWriter(layout);
        writer.Open(path, true);
        writer.Row.SetInt32(0, 42);
        writer.WriteRow();
        writer.Close();
        using var reader = new BcsvReader();
        reader.Open(path);
        // Reader.Layout returns a non-owning layout
        var borrowed = reader.Layout;
        Assert.True(borrowed.ColumnCount > 0);
        borrowed.Dispose(); // non-owning — should be a no-op
        borrowed.Dispose(); // double dispose of non-owning — also safe
    }

    // ── Cycle 3: Array round-trip tests for new P/Invoke types ──────────

    [Fact]
    public void Row_ArrayAccess_Bool()
    {
        var path = TmpFile("bool_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 4; i++)
            layout.AddColumn($"b{i}", ColumnType.Bool);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<bool> src = stackalloc bool[] { true, false, true, false };
        writer.Row.SetBools(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<bool> dst = stackalloc bool[4];
        reader.Row.GetBools(0, dst);
        for (int i = 0; i < 4; i++)
            Assert.Equal(src[i], dst[i]);
    }

    [Fact]
    public void Row_ArrayAccess_UInt8()
    {
        var path = TmpFile("uint8_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 4; i++)
            layout.AddColumn($"u8_{i}", ColumnType.UInt8);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<byte> src = stackalloc byte[] { 0, 127, 255, 42 };
        writer.Row.SetUInt8s(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<byte> dst = stackalloc byte[4];
        reader.Row.GetUInt8s(0, dst);
        Assert.Equal(src.ToArray(), dst.ToArray());
    }

    [Fact]
    public void Row_ArrayAccess_UInt16()
    {
        var path = TmpFile("uint16_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 4; i++)
            layout.AddColumn($"u16_{i}", ColumnType.UInt16);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<ushort> src = stackalloc ushort[] { 0, 1000, 65535, 42 };
        writer.Row.SetUInt16s(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<ushort> dst = stackalloc ushort[4];
        reader.Row.GetUInt16s(0, dst);
        Assert.Equal(src.ToArray(), dst.ToArray());
    }

    [Fact]
    public void Row_ArrayAccess_UInt32()
    {
        var path = TmpFile("uint32_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 3; i++)
            layout.AddColumn($"u32_{i}", ColumnType.UInt32);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<uint> src = stackalloc uint[] { 0, 2_000_000_000, 4_294_967_295 };
        writer.Row.SetUInt32s(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<uint> dst = stackalloc uint[3];
        reader.Row.GetUInt32s(0, dst);
        Assert.Equal(src.ToArray(), dst.ToArray());
    }

    [Fact]
    public void Row_ArrayAccess_UInt64()
    {
        var path = TmpFile("uint64_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 3; i++)
            layout.AddColumn($"u64_{i}", ColumnType.UInt64);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<ulong> src = stackalloc ulong[] { 0, 9_999_999_999, ulong.MaxValue };
        writer.Row.SetUInt64s(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<ulong> dst = stackalloc ulong[3];
        reader.Row.GetUInt64s(0, dst);
        Assert.Equal(src.ToArray(), dst.ToArray());
    }

    [Fact]
    public void Row_ArrayAccess_Int8()
    {
        var path = TmpFile("int8_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 4; i++)
            layout.AddColumn($"i8_{i}", ColumnType.Int8);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<sbyte> src = stackalloc sbyte[] { -128, -1, 0, 127 };
        writer.Row.SetInt8s(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<sbyte> dst = stackalloc sbyte[4];
        reader.Row.GetInt8s(0, dst);
        Assert.Equal(src.ToArray(), dst.ToArray());
    }

    [Fact]
    public void Row_ArrayAccess_Int16()
    {
        var path = TmpFile("int16_arr.bcsv");
        using var layout = new BcsvLayout();
        for (int i = 0; i < 4; i++)
            layout.AddColumn($"i16_{i}", ColumnType.Int16);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(path, true);
        Span<short> src = stackalloc short[] { short.MinValue, -1, 0, short.MaxValue };
        writer.Row.SetInt16s(0, src);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.ReadNext());
        Span<short> dst = stackalloc short[4];
        reader.Row.GetInt16s(0, dst);
        Assert.Equal(src.ToArray(), dst.ToArray());
    }

    // ════════════════════════════════════════════════════════════════════
    // 1.5.20 defect regressions (com.bcsv.unity reports, ADR-0006)
    // ════════════════════════════════════════════════════════════════════

    [Fact]
    public void Defect2_GetDouble_WidensLosslessTypes()
    {
        // The Unity consumer's case: float poses and uint32 indices read
        // through GetDouble used to return a silent 0.0.
        using var layout = new BcsvLayout();
        layout.AddColumn("pose", ColumnType.Float);
        layout.AddColumn("idx", ColumnType.UInt32);
        layout.AddColumn("flag", ColumnType.Bool);
        layout.AddColumn("small", ColumnType.Int32);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(TmpFile("widen.bcsv"), true);
        writer.Row.SetFloat(0, 3.5f);
        writer.Row.SetUInt32(1, 4_000_000_000);
        writer.Row.SetBool(2, true);
        writer.Row.SetInt32(3, -2_000_000_000);
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(TmpFile("widen.bcsv"));
        Assert.True(reader.ReadNext());
        Assert.Equal(3.5, reader.Row.GetDouble(0));
        Assert.Equal(4_000_000_000.0, reader.Row.GetDouble(1));
        Assert.Equal(1.0, reader.Row.GetDouble(2));
        Assert.Equal(-2_000_000_000.0, reader.Row.GetDouble(3));
    }

    [Fact]
    public void Defect2_WrongTypeGetter_Throws()
    {
        // Up to 1.5.19 these returned a silent 0/false/null; now every strict
        // mismatch is loud (ADR-0006). GetDouble additionally refuses int64,
        // uint64 and string — no silent inexact conversion either.
        using var layout = new BcsvLayout();
        layout.AddColumn("dbl", ColumnType.Double);
        layout.AddColumn("i64", ColumnType.Int64);
        layout.AddColumn("u64", ColumnType.UInt64);
        layout.AddColumn("txt", ColumnType.String);

        using var writer = new BcsvWriter(layout, "flat");
        writer.Open(TmpFile("strict.bcsv"), true);
        writer.Row.SetDouble(0, 1.5);
        writer.Row.SetInt64(1, -9_000_000_000);
        writer.Row.SetUInt64(2, 1_000_000_000_000_000_000);
        writer.Row.SetString(3, "hello");
        writer.WriteRow();
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(TmpFile("strict.bcsv"));
        Assert.True(reader.ReadNext());
        var row = reader.Row;

        Assert.Throws<BcsvException>(() => row.GetFloat(0));    // no narrowing
        Assert.Throws<BcsvException>(() => row.GetInt32(0));    // no reinterpreting
        Assert.Throws<BcsvException>(() => row.GetString(0));
        Assert.Throws<BcsvException>(() => row.GetDouble(1));   // i64 > 2^53
        Assert.Throws<BcsvException>(() => row.GetDouble(2));   // u64 > 2^53
        Assert.Throws<BcsvException>(() => row.GetDouble(3));   // string
        Assert.Throws<BcsvException>(() => row.GetInt32(999));  // out of range
        Assert.Throws<BcsvException>(() => row.GetDouble(0 - 1));

        // The exact-typed getters still work.
        Assert.Equal(1.5, row.GetDouble(0));
        Assert.Equal(-9_000_000_000L, row.GetInt64(1));
        Assert.Equal(1_000_000_000_000_000_000UL, row.GetUInt64(2));
        Assert.Equal("hello", row.GetString(3));
    }

    [Fact]
    public void Defect1_DisposeFromFinalizerPathClosesWriter()
    {
        // Dispose() on a still-open writer must close the file (footer!) —
        // the ManagedCloseBeforeDestroy path the GC finalizer takes. Before
        // 1.5.20, destroy-without-close left a header whose row count never
        // made it to disk.
        var path = TmpFile("finalizer_close.bcsv");
        var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var writer = new BcsvWriter(layout, "delta");   // deliberately undisposed
        writer.Open(path, true);
        using (writer)   // no explicit Close(): Dispose must do it
        {
            for (int i = 0; i < 100; i++)
            {
                writer.Row.SetInt32(0, i);
                writer.WriteRow();
            }
        }
        GC.SuppressFinalize(writer);

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(100, reader.RowCount);
        Assert.True(reader.Read(99));
        Assert.Equal(99, reader.Row.GetInt32(0));
        layout.Dispose();
    }

    [Fact]
    public void Defect1_ConcurrentDisposeDestroysOnce()
    {
        // The old check-then-act on _handle let Dispose race the finalizer
        // (or two threads) into a native double-free. With the Interlocked
        // claim, every handle dies exactly once, from whichever caller wins.
        for (int rep = 0; rep < 20; rep++)
        {
            var layout = new BcsvLayout();
            layout.AddColumn("x", ColumnType.Int32);
            var writer = new BcsvWriter(layout);
            writer.Open(TmpFile("race.bcsv"), true);
            writer.Row.SetInt32(0, rep);
            writer.WriteRow();

            var threads = new Thread[4];
            for (int t = 0; t < threads.Length; t++)
                threads[t] = new Thread(writer.Dispose);
            foreach (var th in threads) th.Start();
            foreach (var th in threads) th.Join();
            layout.Dispose();   // also racing the writer's borrowed layout
        }
        // No crash inside the process == the claim worked. Verify the file of
        // the last repetition reopens cleanly for good measure.
        using var reader = new BcsvReader();
        Assert.True(reader.TryOpen(TmpFile("race.bcsv")));
    }

    [Fact]
    public void Defect1_DoubleDisposeIsSafe()
    {
        var layout = new BcsvLayout();
        layout.AddColumn("x", ColumnType.Int32);
        var writer = new BcsvWriter(layout);
        writer.Open(TmpFile("double.bcsv"), true);
        writer.Row.SetInt32(0, 1);
        writer.WriteRow();

        writer.Dispose();
        writer.Dispose();          // must be a no-op, no native call
        layout.Dispose();
        layout.Dispose();

        using var reader = new BcsvReader();
        reader.Open(TmpFile("double.bcsv"));
        Assert.Equal(1, reader.RowCount);
    }

    [Fact]
    public void Writer_IsPoisonedLifecycle()
    {
        // The B1 API surface: poison is observable, and flush clears it.
        using var layout = new BcsvLayout();
        for (int i = 0; i < 300; i++)
            layout.AddColumn($"s{i}", ColumnType.String);

        using var writer = new BcsvWriter(layout, "zoh");
        writer.Open(TmpFile("poison.bcsv"), true);
        Assert.False(writer.IsPoisoned);

        var big = new string('x', 65535);
        for (int i = 0; i < 300; i++) writer.Row.SetString(i, big);
        Assert.Throws<BcsvException>(() => writer.WriteRow());   // > MAX_ROW_LENGTH
        Assert.True(writer.IsPoisoned);

        for (int i = 0; i < 300; i++) writer.Row.SetString(i, "ok");
        Assert.Throws<BcsvException>(() => writer.WriteRow());   // still refused
        writer.Flush();                                          // resync at boundary
        Assert.False(writer.IsPoisoned);
        writer.WriteRow();                                       // resumes
    }

    [Fact]
    public void Writer_FlushWithoutWaitWritesTheSameFile()
    {
        // Flush(wait: false) (1.5.23) closes the same packets as Flush(), so the
        // files are identical apart from the creation time (header bytes 4..11) and
        // the header checksum, the 4 bytes in front of the first packet.
        using var layout = new BcsvLayout();
        layout.AddColumn("i", ColumnType.Int32);
        layout.AddColumn("x", ColumnType.Double);

        void WriteFile(string path, bool wait)
        {
            using var writer = new BcsvWriter(layout);
            writer.Open(path, true, 6, 64);
            for (int i = 0; i < 5000; i++)
            {
                writer.Row.SetInt32(0, i);
                writer.Row.SetDouble(1, i * 0.25);
                writer.WriteRow();
                if ((i + 1) % 1000 == 0) writer.Flush(wait);
            }
            writer.Flush(wait);                                  // empty packet
            writer.Close();
        }

        WriteFile(TmpFile("wait.bcsv"), true);
        WriteFile(TmpFile("nowait.bcsv"), false);
        var a = File.ReadAllBytes(TmpFile("wait.bcsv"));
        var b = File.ReadAllBytes(TmpFile("nowait.bcsv"));
        foreach (var bytes in new[] { a, b })
        {
            Array.Clear(bytes, 4, 8);
            Array.Clear(bytes, bytes.AsSpan().IndexOf("PKCT"u8) - 4, 4);
        }
        Assert.Equal(a, b);

        using var reader = new BcsvReader();
        reader.Open(TmpFile("nowait.bcsv"));
        Assert.Equal(5000, reader.RowCount);
    }
}
