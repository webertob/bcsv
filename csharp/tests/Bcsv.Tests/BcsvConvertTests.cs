// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System.Text;
using Xunit;

namespace Bcsv.Tests;

/// <summary><see cref="BcsvFile.Convert"/> (1.6).</summary>
public class BcsvConvertTests : IDisposable
{
    private const int Count = 20000;   // several 64 KiB packets
    private readonly string _tmpDir;

    public BcsvConvertTests()
    {
        _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_convert_tests_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(_tmpDir);
    }

    public void Dispose()
    {
        if (Directory.Exists(_tmpDir)) Directory.Delete(_tmpDir, recursive: true);
        GC.SuppressFinalize(this);
    }

    private string TmpFile(string name) => Path.Combine(_tmpDir, name);

    /// <summary>A file of 1.6 content: sparse rows, zstd, metadata and every small float type.</summary>
    private string Source(string rowCodec = "delta_sparse", FileFlags flags = FileFlags.BatchCompress | FileFlags.ZstdCompress,
                          bool new16 = true)
    {
        var path = TmpFile("source.bcsv");
        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32).AddColumn("text", ColumnType.String);
        if (new16)
            layout.AddColumn("h", ColumnType.Float16).AddColumn("a", ColumnType.Float8E4M3)
                  .AddColumn("b", ColumnType.Float8E5M2);
        using var writer = new BcsvWriter(layout, rowCodec);
        if (new16) writer.SetMetadata(new BcsvMetadata { ["k"] = "v" });
        writer.SetCreationTime(1234567890);
        writer.Open(path, overwrite: true, blockSizeKb: 64, flags: flags);
        if (new16) writer.SetFooterMetadata(new BcsvMetadata { ["f"] = 1 });
        for (int i = 0; i < Count; i++)
        {
            writer.Row.SetInt32(0, i);
            writer.Row.SetString(1, "row-" + i * 7919 % 100003);
            if (new16)
            {
                writer.Row.SetFloat16(2, i % 2048);   // exact in Float16
                writer.Row.SetFloat8(3, i % 8);
                writer.Row.SetFloat8(4, i % 4);
            }
            writer.WriteRow();
        }
        writer.Close();
        return path;
    }

    private static int Rows(string path, bool widened = false)
    {
        using var reader = new BcsvReader();
        reader.Open(path, rebuildFooter: true);
        int i = 0;
        while (reader.ReadNext())
        {
            Assert.Equal(i, reader.Row.GetInt32(0));
            Assert.Equal("row-" + i * 7919 % 100003, reader.Row.GetString(1));
            if (reader.Layout.ColumnCount > 2)
            {
                Assert.Equal((float)(i % 2048), widened ? reader.Row.GetFloat(2) : reader.Row.GetFloat16(2));
                Assert.Equal((float)(i % 8), widened ? reader.Row.GetFloat(3) : reader.Row.GetFloat8(3));
                Assert.Equal((float)(i % 4), widened ? reader.Row.GetFloat(4) : reader.Row.GetFloat8(4));
            }
            i++;
        }
        return i;
    }

    private static string Magic(string path) => Encoding.ASCII.GetString(File.ReadAllBytes(path), 0, 4);

    private static FileFlags Flags(string path)
    {
        using var reader = new BcsvReader();
        reader.Open(path, rebuildFooter: true);
        return reader.FileFlags;
    }

    [Fact]
    public void WithoutOptions_CopiesThePackets()
    {
        var input = Source();
        var output = TmpFile("copy.bcsv");
        var report = BcsvFile.Convert(input, output);
        Assert.Equal(Count, report.Rows);
        Assert.True(report.PacketsCopied);
        Assert.Empty(report.Changes);
        Assert.Equal(File.ReadAllBytes(input), File.ReadAllBytes(output));
    }

    [Fact]
    public void To16_WithOtherCodecsAndMetadata()
    {
        var input = Source("delta", FileFlags.BatchCompress);
        var output = TmpFile("sparse.bcsv");
        var header = new BcsvMetadata { ["new"] = true };
        header.SetColumn(0, "unit", "1");
        var report = BcsvFile.Convert(input, output, new BcsvConvertOptions
        {
            RowCodec = "delta_sparse",
            FileCodec = "packet_zstd_batch",
            CompressionLevel = 3,
            BlockSizeKb = 128,
            HeaderMetadata = header,
            FooterMetadata = new BcsvMetadata { ["g"] = 2 },
        });
        Assert.False(report.PacketsCopied);
        Assert.Equal(Count, report.Rows);
        Assert.Contains(report.Changes, c => c.Contains("delta_sparse"));
        var flags = Flags(output);
        Assert.True(flags.HasFlag(FileFlags.DeltaSparse));
        Assert.True(flags.HasFlag(FileFlags.ZstdCompress));
        Assert.True(flags.HasFlag(FileFlags.HeaderMetadata));
        Assert.Equal(Count, Rows(output));
        using var reader = new BcsvReader();
        reader.Open(output);
        Assert.Equal(1234567890, reader.CreationTime);
        Assert.Equal(true, reader.HeaderMetadata["new"]);
        Assert.Equal("v", reader.HeaderMetadata["k"]);       // merged into those of the input
        Assert.Equal(2L, reader.FooterMetadata["g"]);
        Assert.Equal(1L, reader.FooterMetadata["f"]);
    }

    [Fact]
    public void CreationTime_ZeroGivesEqualBytes()
    {
        var input = Source();
        string first = TmpFile("a.bcsv"), second = TmpFile("b.bcsv");
        BcsvFile.Convert(input, first, new BcsvConvertOptions { CreationTime = 0 });
        BcsvFile.Convert(input, second, new BcsvConvertOptions { CreationTime = 0 });
        Assert.Equal(File.ReadAllBytes(first), File.ReadAllBytes(second));
        using (var reader = new BcsvReader())
        {
            reader.Open(first);
            Assert.Equal(0, reader.CreationTime);
        }
        Assert.Throws<ArgumentOutOfRangeException>(() =>
            BcsvFile.Convert(input, second, new BcsvConvertOptions { CreationTime = -1, Overwrite = true }));

        using var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32);
        var columns = new Dictionary<int, Array> { [0] = new[] { 1, 2, 3 } };
        BcsvColumns.WriteColumns(first, layout, columns, 3, overwrite: true, creationTime: 0);
        BcsvColumns.WriteColumns(second, layout, columns, 3, overwrite: true, creationTime: 0);
        Assert.Equal(File.ReadAllBytes(first), File.ReadAllBytes(second));
    }

    [Fact]
    public void To15_LosesNothingWithoutAnOption()
    {
        var input = Source();
        var output = TmpFile("old.bcsv");
        var options = new BcsvConvertOptions { Target = BcsvFormat.V1_5 };

        var error = Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output, options));
        Assert.Contains("k", error.Message);
        Assert.False(File.Exists(output));
        options.DropMetadata = true;
        error = Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output, options));
        Assert.Contains("h", error.Message);
        Assert.False(File.Exists(output));

        options.WidenSmallFloats = true;
        var report = BcsvFile.Convert(input, output, options);
        Assert.Equal(Count, report.Rows);
        Assert.NotEmpty(report.Changes);
        Assert.Equal("BCS1", Magic(input));
        Assert.Equal("BCSV", Magic(output));
        var flags = Flags(output);
        Assert.Equal(FileFlags.None, flags & (FileFlags.DeltaSparse | FileFlags.ZstdCompress |
                                              FileFlags.HeaderMetadata | FileFlags.SchemaSection));
        Assert.True(flags.HasFlag(FileFlags.DeltaEncoding | FileFlags.BatchCompress));
        Assert.Equal(Count, Rows(output, widened: true));
    }

    [Fact]
    public void To15_WithoutNewContent()
    {
        var input = Source(new16: false);
        var output = TmpFile("old.bcsv");
        BcsvFile.Convert(input, output, new BcsvConvertOptions { Target = BcsvFormat.V1_5 });
        Assert.Equal("BCSV", Magic(output));
        Assert.Equal(Count, Rows(output));
    }

    [Fact]
    public void ExistingOutput_IsKeptUnlessOverwrite()
    {
        var input = Source();
        var output = TmpFile("exists.bcsv");
        File.WriteAllText(output, "keep me");
        Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output));
        Assert.Equal("keep me", File.ReadAllText(output));
        BcsvFile.Convert(input, output, new BcsvConvertOptions { Overwrite = true });
        Assert.Equal(Count, Rows(output));
    }

    [Fact]
    public void BadArguments_Throw()
    {
        var input = Source();
        var output = TmpFile("out.bcsv");
        Assert.Throws<ArgumentNullException>(() => BcsvFile.Convert(null!, output));
        Assert.Throws<ArgumentNullException>(() => BcsvFile.Convert(input, null!));
        Assert.Throws<BcsvException>(() => BcsvFile.Convert(TmpFile("absent"), output));
        Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output, new BcsvConvertOptions { RowCodec = "nope" }));
        Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output,
            new BcsvConvertOptions { HeaderMetadata = new BcsvMetadata { ["bcsv.new"] = 1 } }));
        Assert.False(File.Exists(output));
    }

    [Theory]
    [InlineData(0.99)]
    [InlineData(0.6)]
    [InlineData(0.3)]
    public void InterruptedInput_IsNoError(double keep)
    {
        var input = Source();
        var bytes = File.ReadAllBytes(input);
        File.WriteAllBytes(input, bytes[..(int)(bytes.Length * keep)]);
        var output = TmpFile("out.bcsv");
        var report = BcsvFile.Convert(input, output);
        Assert.NotEmpty(report.Changes);
        Assert.Equal(report.Rows, Rows(output));
        Assert.True(report.Rows <= Count);
    }

    [Fact]
    public void DamagedInput_ThrowsUnlessSalvaged()
    {
        var input = Source();
        var bytes = File.ReadAllBytes(input);
        for (int i = bytes.Length / 2; i < bytes.Length / 2 + 8; i++) bytes[i] ^= 0xFF;
        File.WriteAllBytes(input, bytes);
        var output = TmpFile("out.bcsv");
        Assert.Throws<BcsvException>(() => BcsvFile.Convert(input, output));
        Assert.False(File.Exists(output));
        var report = BcsvFile.Convert(input, output, new BcsvConvertOptions { Salvage = true });
        Assert.InRange(report.Rows, 1, Count - 1);
        Assert.Equal(report.Rows, Rows(output));
    }
}
