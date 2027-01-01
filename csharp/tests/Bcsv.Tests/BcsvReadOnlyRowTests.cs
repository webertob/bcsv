// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using Xunit;

namespace Bcsv.Tests;

/// <summary>
/// The rows of readers and samplers are read-only: a value set there would reappear in
/// later rows, because the next row reuses the cells that did not change.
/// </summary>
public class BcsvReadOnlyRowTests : IDisposable
{
    private readonly string _tmpDir;

    public BcsvReadOnlyRowTests()
    {
        _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_ro_tests_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(_tmpDir);
    }

    public void Dispose()
    {
        if (Directory.Exists(_tmpDir)) Directory.Delete(_tmpDir, recursive: true);
        GC.SuppressFinalize(this);
    }

    private string TmpFile(string name) => Path.Combine(_tmpDir, name);

    private static BcsvLayout Columns()
    {
        var layout = new BcsvLayout();
        layout.AddColumn("i", ColumnType.Int32).AddColumn("s", ColumnType.String);
        return layout;
    }

    private string Recording()
    {
        var path = TmpFile("rec.bcsv");
        using var layout = Columns();
        using var writer = new BcsvWriter(layout, "zoh");
        writer.Open(path);
        writer.Row.SetInt32(0, 7);
        writer.Row.SetString(1, "same");
        for (int i = 0; i < 3; i++) writer.WriteRow();
        writer.Close();
        return path;
    }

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
        foreach (var change in changes) Assert.Throws<InvalidOperationException>(change);
    }

    [Fact]
    public void ReaderRow_CannotBeChanged()
    {
        using var reader = new BcsvReader();
        reader.Open(Recording());
        int rows = 0;
        foreach (var row in reader)
        {
            AssertReadOnly(row);
            AssertReadOnly(reader.Row);
            Assert.Equal(7, row.GetInt32(0));
            Assert.Equal("same", row.GetString(1));
            rows++;
        }
        Assert.Equal(3, rows);
        Assert.True(reader.Read(1));
        AssertReadOnly(reader.Row);
    }

    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void SamplerRow_CannotBeChanged(bool selection)
    {
        using var reader = new BcsvReader();
        reader.Open(Recording());
        using var sampler = new BcsvSampler(reader);
        if (selection) sampler.SetSelection("X[0][0], X[0][1]");
        Assert.True(sampler.Next());
        AssertReadOnly(sampler.Row);
        Assert.Equal(7, sampler.Row.GetInt32(0));
    }

    [Fact]
    public void CsvReaderRow_CannotBeChanged()
    {
        var path = TmpFile("in.csv");
        File.WriteAllText(path, "i,s\n1,a\n");
        using var layout = Columns();
        using var reader = new BcsvCsvReader(layout);
        reader.Open(path);
        Assert.True(reader.ReadNext());
        AssertReadOnly(reader.Row);
        Assert.Equal(1, reader.Row.GetInt32(0));
    }

    [Fact]
    public void WriterRows_CanBeChanged_AndTakeAReaderRow()
    {
        using var reader = new BcsvReader();
        reader.Open(Recording());
        Assert.True(reader.ReadNext());

        using var layout = Columns();
        var copy = TmpFile("copy.bcsv");
        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(copy);
            writer.Write(reader.Row);   // passing a reader's row on is a read
            writer.Row.SetInt32(0, 1);
            writer.Row.Set(1, "changed");
            writer.Row.Clear();
            writer.WriteRow();
            writer.Close();
        }
        using var csv = new BcsvCsvWriter(layout);
        csv.Open(TmpFile("out.csv"));
        csv.Row.SetInt32(0, 1);
        csv.Write(reader.Row);
        csv.Close();

        using var check = new BcsvReader();
        check.Open(copy);
        Assert.True(check.ReadNext());
        Assert.Equal("same", check.Row.GetString(1));
    }
}
