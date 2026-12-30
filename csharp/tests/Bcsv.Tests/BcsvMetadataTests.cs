// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using Xunit;

namespace Bcsv.Tests;

/// <summary>Metadata, creation time and footer state of files (1.6).</summary>
public class BcsvMetadataTests : IDisposable
{
    private readonly string _tmpDir;

    public BcsvMetadataTests()
    {
        _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_meta_tests_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(_tmpDir);
    }

    public void Dispose()
    {
        if (Directory.Exists(_tmpDir)) Directory.Delete(_tmpDir, recursive: true);
        GC.SuppressFinalize(this);
    }

    private string TmpFile(string name) => Path.Combine(_tmpDir, name);

    private static BcsvLayout IdValue()
    {
        var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32).AddColumn("value", ColumnType.Double);
        return layout;
    }

    private static void Rows(BcsvWriter writer, int rows)
    {
        for (int i = 0; i < rows; i++)
        {
            writer.Row.SetInt32(0, i);
            writer.Row.SetDouble(1, i * 0.5);
            writer.WriteRow();
        }
    }

    private static BcsvMetadata EveryType() => new()
    {
        ["null"] = null,
        ["bool"] = true,
        ["int64"] = long.MinValue,
        ["uint64"] = ulong.MaxValue,
        ["double"] = -0.125,
        ["string"] = "Grüße\0 after a NUL, \U0001F600",
        ["empty"] = "",
        ["json"] = new BcsvJson("{\"a\": [1, 2]}"),
        ["bytes"] = new byte[] { 0, 1, 0, 255 },
        ["no bytes"] = Array.Empty<byte>(),
        ["ключ"] = 1,
    };

    private static void AssertSame(BcsvMetadata expected, BcsvMetadata actual)
    {
        Assert.Equal(expected.Count, actual.Count);
        foreach (var (key, value) in expected)
        {
            Assert.True(actual.ContainsKey(key), key);
            Assert.Equal(value?.GetType(), actual[key]?.GetType());
            Assert.Equal(value, actual[key]);
        }
    }

    // ── The managed dictionary ─────────────────────────────────────────

    [Fact]
    public void Values_AreStoredAsTheTypesOfAFile()
    {
        var m = new BcsvMetadata
        {
            ["a"] = (sbyte)-1, ["b"] = (byte)2, ["c"] = (short)-3, ["d"] = (ushort)4,
            ["e"] = -5, ["f"] = 6u, ["g"] = 7f, ["h"] = 8ul,
        };
        foreach (var key in new[] { "a", "b", "c", "d", "e", "f" }) Assert.IsType<long>(m[key]);
        Assert.IsType<double>(m["g"]);
        Assert.IsType<ulong>(m["h"]);

        Assert.True(m.TryGet("e", out long e));
        Assert.Equal(-5, e);
        Assert.False(m.TryGet("e", out int _));       // strict, like the native getters
        Assert.False(m.TryGet("h", out long _));
        Assert.False(m.TryGet("absent", out long _));
        Assert.Throws<KeyNotFoundException>(() => m["absent"]);
        Assert.Throws<ArgumentException>(() => m["x"] = 1.5m);
        Assert.Throws<ArgumentException>(() => m["x"] = new object());
        Assert.False(m.ContainsKey("x"));
        Assert.True(m.Remove("a"));
        Assert.Equal(7, m.Count);

        m.SetColumn(3, "unit", "m/s");
        Assert.Equal("m/s", m["bcsv.col.3.unit"]);
        Assert.True(m.TryGetColumn(3, "unit", out string? unit));
        Assert.Equal("m/s", unit);
        Assert.False(m.TryGetColumn(2, "unit", out string? _));
    }

    // ── Write and read ─────────────────────────────────────────────────

    [Theory]
    [InlineData("flat", FileFlags.None)]
    [InlineData("zoh", FileFlags.BatchCompress)]
    [InlineData("delta", FileFlags.BatchCompress | FileFlags.ZstdCompress)]
    [InlineData("delta_sparse", FileFlags.BatchCompress)]
    [InlineData("delta_sparse", FileFlags.BatchCompress | FileFlags.ZstdCompress)]
    public void HeaderAndFooter_RoundTrip(string rowCodec, FileFlags flags)
    {
        var path = TmpFile("meta.bcsv");
        var header = EveryType();
        header.SetColumn(0, "unit", "1");
        header.SetColumn(1, "monotonic", true);
        var footer = new BcsvMetadata { ["rows"] = 50 };
        footer.SetColumn(1, "nulls_filled", 3ul);

        using (var layout = IdValue())
        using (var writer = new BcsvWriter(layout, rowCodec))
        {
            writer.SetMetadata(header);
            writer.Open(path, flags: flags);
            writer.SetFooterMetadata(footer);   // any time before Close
            Rows(writer, 50);
            Assert.True(writer.FileFlags.HasFlag(FileFlags.HeaderMetadata));
            writer.Close();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.FileFlags.HasFlag(FileFlags.HeaderMetadata));
        Assert.Equal(flags.HasFlag(FileFlags.ZstdCompress), reader.FileFlags.HasFlag(FileFlags.ZstdCompress));
        Assert.Equal(rowCodec == "delta_sparse", reader.FileFlags.HasFlag(FileFlags.DeltaSparse));
        Assert.True(reader.HasFooter);

        AssertSame(header, reader.HeaderMetadata);
        AssertSame(footer, reader.FooterMetadata);

        var user = reader.Metadata;   // both, without "bcsv."
        Assert.Equal(EveryType().Count + 1, user.Count);
        Assert.Equal(50L, user["rows"]);
        Assert.DoesNotContain(user, pair => pair.Key.StartsWith("bcsv."));
        user["rows"] = 0;             // a copy
        Assert.Equal(50L, reader.Metadata["rows"]);
        Assert.True(reader.FooterMetadata.TryGetColumn(1, "nulls_filled", out ulong filled));
        Assert.Equal(3ul, filled);

        int count = 0;
        while (reader.ReadNext()) Assert.Equal(count++, reader.Row.GetInt32(0));
        Assert.Equal(50, count);
    }

    [Theory]
    [InlineData("delta_sparse", FileFlags.BatchCompress | FileFlags.ZstdCompress)]
    [InlineData("delta_sparse", FileFlags.None)]
    public void SmallFloats_WithSparseRowsAndZstd(string rowCodec, FileFlags flags)
    {
        var path = TmpFile("small.bcsv");
        using (var layout = new BcsvLayout())
        {
            layout.AddColumn("h", ColumnType.Float16).AddColumn("a", ColumnType.Float8E4M3)
                  .AddColumn("b", ColumnType.Float8E5M2);
            using var writer = new BcsvWriter(layout, rowCodec);
            writer.Open(path, flags: flags);
            for (int i = 0; i < 100; i++)
            {
                writer.Row.SetFloat16(0, i);
                writer.Row.SetFloat8(1, i % 8);
                writer.Row.SetFloat8(2, -(i % 4));
                writer.WriteRow();
            }
            writer.Close();
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.True(reader.FileFlags.HasFlag(FileFlags.DeltaSparse));
        Assert.Equal(flags.HasFlag(FileFlags.ZstdCompress), reader.FileFlags.HasFlag(FileFlags.ZstdCompress));
        int rows = 0;
        while (reader.ReadNext())
        {
            Assert.Equal((float)rows, reader.Row.GetFloat16(0));
            Assert.Equal((float)(rows % 8), reader.Row.GetFloat8(1));
            Assert.Equal((float)-(rows % 4), reader.Row.GetFloat8(2));
            rows++;
        }
        Assert.Equal(100, rows);
    }

    [Fact]
    public void CreationTime_SetUnknownAndDefault()
    {
        using var layout = IdValue();
        long before = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        foreach (var (time, name) in new (long?, string)[] { (1234567890L, "set"), (0L, "unknown"), (null, "now") })
        {
            var path = TmpFile(name);
            using (var writer = new BcsvWriter(layout))
            {
                if (time != null) writer.SetCreationTime(time.Value);
                writer.Open(path);
                Rows(writer, 1);
                writer.Close();
            }
            using var reader = new BcsvReader();
            reader.Open(path);
            if (time != null) Assert.Equal(time.Value, reader.CreationTime);
            else Assert.InRange(reader.CreationTime, before, DateTimeOffset.UtcNow.ToUnixTimeSeconds() + 1);
        }
    }

    [Fact]
    public void Writer_RefusesWhatItCannotStore()
    {
        using var layout = IdValue();
        using var writer = new BcsvWriter(layout);
        Assert.Throws<ArgumentNullException>(() => writer.SetMetadata(null!));
        Assert.Throws<ArgumentOutOfRangeException>(() => writer.SetCreationTime(-1));
        Assert.Throws<BcsvException>(() => writer.SetMetadata(new BcsvMetadata { ["bcsv.new"] = 1 }));
        Assert.Throws<BcsvException>(() => writer.SetMetadata(new BcsvMetadata { ["bcsv.col.0.unit"] = 1 }));
        var attribute = new BcsvMetadata();
        attribute.SetColumn(2, "unit", "m");   // the layout has two columns
        Assert.Throws<BcsvException>(() => writer.SetMetadata(attribute));
        Assert.Contains("bcsv_writer_set_metadata", writer.ErrorMessage);
        // A lone surrogate is not silently replaced.
        Assert.ThrowsAny<ArgumentException>(() => writer.SetMetadata(new BcsvMetadata { ["k"] = "\uD800" }));
        writer.SetMetadata(new BcsvMetadata { ["twice"] = 1 });
        Assert.Throws<BcsvException>(() => writer.SetFooterMetadata(new BcsvMetadata { ["twice"] = 2 }));

        writer.Open(TmpFile("open.bcsv"));
        Assert.Throws<BcsvException>(() => writer.SetMetadata(new BcsvMetadata()));
        Assert.Throws<BcsvException>(() => writer.SetCreationTime(1));
        writer.Close();

        writer.SetFooterMetadata(new BcsvMetadata { ["k"] = 1 });
        Assert.False(writer.TryOpen(TmpFile("stream.bcsv"), flags: FileFlags.StreamMode));

        writer.Dispose();
        Assert.Throws<BcsvException>(() => writer.SetMetadata(new BcsvMetadata()));
    }

    // ── CopyMetadata ───────────────────────────────────────────────────

    [Fact]
    public void CopyMetadata_TakesTheHeaderAndSelectsColumns()
    {
        var source = TmpFile("source.bcsv");
        var header = new BcsvMetadata { ["name"] = "run 1" };
        header.SetColumn(0, "unit", "s");
        header.SetColumn(1, "unit", "V");
        using (var layout = IdValue())
        using (var writer = new BcsvWriter(layout))
        {
            writer.SetMetadata(header);
            writer.SetFooterMetadata(new BcsvMetadata { ["footer only"] = 1 });
            writer.Open(source);
            writer.Close();
        }

        using var reader = new BcsvReader();
        reader.Open(source);

        var same = TmpFile("same.bcsv");
        using (var layout = IdValue())
        using (var writer = new BcsvWriter(layout))
        {
            writer.CopyMetadata(reader);
            writer.Open(same);
            writer.Close();
        }
        using var check = new BcsvReader();
        check.Open(same);
        AssertSame(header, check.HeaderMetadata);
        Assert.Equal(0, check.FooterMetadata.Count);
        check.Close();

        var other = TmpFile("other.bcsv");
        using (var layout = new BcsvLayout())
        {
            layout.AddColumn("volts", ColumnType.Double).AddColumn("new", ColumnType.Int32);
            using var writer = new BcsvWriter(layout);
            writer.CopyMetadata(reader, new[] { 1, -1 });
            writer.Open(other);
            writer.Close();
        }
        check.Open(other);
        var copied = check.HeaderMetadata;
        Assert.Equal(2, copied.Count);
        Assert.Equal("run 1", copied["name"]);
        Assert.Equal("V", copied["bcsv.col.0.unit"]);

        reader.Close();
        using var layout2 = IdValue();
        using var third = new BcsvWriter(layout2);
        Assert.Throws<BcsvException>(() => third.CopyMetadata(reader));
        reader.Dispose();
        Assert.Throws<BcsvException>(() => third.CopyMetadata(reader));
        Assert.Throws<ArgumentNullException>(() => third.CopyMetadata(null!));
    }

    // ── Footer and interrupted files ───────────────────────────────────

    [Fact]
    public void HasFooter_IsFalseForStreamAndInterruptedFiles()
    {
        var stream = TmpFile("stream.bcsv");
        var cut = TmpFile("cut.bcsv");
        using (var layout = IdValue())
        using (var writer = new BcsvWriter(layout))
        {
            writer.SetMetadata(new BcsvMetadata { ["k"] = "survives" });
            writer.Open(stream, flags: FileFlags.StreamMode);
            Rows(writer, 5);
            writer.Close();
            writer.SetMetadata(new BcsvMetadata { ["k"] = "survives" });
            writer.Open(cut);
            Rows(writer, 5);
            writer.Close();
        }
        var bytes = File.ReadAllBytes(cut);
        File.WriteAllBytes(cut, bytes[..^1]);   // the footer is cut, all rows are there

        foreach (var (path, rebuild) in new[] { (stream, false), (cut, true) })
        {
            using var reader = new BcsvReader();
            if (rebuild) reader.Open(path, rebuildFooter: true);
            else reader.Open(path);
            Assert.False(reader.HasFooter);
            Assert.Equal("survives", reader.Metadata["k"]);
            Assert.Equal(0, reader.FooterMetadata.Count);
            int rows = 0;
            while (reader.ReadNext()) rows++;
            Assert.Equal(5, rows);
        }
    }

    [Fact]
    public void ParseErrorCount_CountsCellsAndLines()
    {
        var path = TmpFile("bad.csv");
        File.WriteAllText(path, "id,value\n1,2.5\nx,1\n3\n4,5\n");
        using var layout = IdValue();
        using var reader = new BcsvCsvReader(layout);
        reader.Open(path);
        Assert.Equal(0, reader.ParseErrorCount);
        int rows = 0;
        while (reader.ReadNext()) rows++;
        Assert.Equal(3, rows);
        Assert.Equal(2, reader.ParseErrorCount);
    }
}
