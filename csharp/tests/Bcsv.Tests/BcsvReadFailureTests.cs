// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using Xunit;

namespace Bcsv.Tests;

/// <summary>
/// A row or packet that cannot be read throws; <c>false</c>, <c>null</c> and the
/// end of a loop mean the end of the data only.
/// </summary>
public class BcsvReadFailureTests : IDisposable
{
    private const int Rows = 20000;
    private const int MaxRowLength = (1 << 24) - 2;   // bcsv::MAX_ROW_LENGTH

    private readonly string _tmpDir;

    public BcsvReadFailureTests()
    {
        _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_csharp_fail_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(_tmpDir);
    }

    public void Dispose()
    {
        if (Directory.Exists(_tmpDir))
            Directory.Delete(_tmpDir, recursive: true);
    }

    private string TmpFile(string name) => Path.Combine(_tmpDir, name);

    private static BcsvLayout IdAndText()
    {
        var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32).AddColumn("text", ColumnType.String);
        return layout;
    }

    private static string Text(int i) => $"row-{i * 7919L % 100003}";

    /// <summary>Several 64 KiB packets, each checked before its first row is decoded.</summary>
    private string Recording(string name = "good.bcsv")
    {
        var path = TmpFile(name);
        using var layout = IdAndText();
        using var writer = new BcsvWriter(layout);
        writer.Open(path, overwrite: true, blockSizeKb: 64);
        for (int i = 0; i < Rows; i++)
        {
            writer.Row.SetInt32(0, i);
            writer.Row.SetString(1, Text(i));
            writer.WriteRow();
        }
        writer.Close();
        return path;
    }

    /// <summary>A recording with a packet in the middle overwritten.</summary>
    private string DamagedRecording()
    {
        var path = Recording("damaged.bcsv");
        var bytes = File.ReadAllBytes(path);
        for (int i = bytes.Length / 2; i < bytes.Length / 2 + 8; i++) bytes[i] ^= 0xFF;
        File.WriteAllBytes(path, bytes);
        return path;
    }

    private static void AssertRow(BcsvRow row, int i)
    {
        Assert.Equal(i, row.GetInt32(0));
        Assert.Equal(Text(i), row.GetString(1));
    }

    // ── BcsvReader ──────────────────────────────────────────────────────

    [Fact]
    public void ReadNext_OnADamagedPacket_ThrowsTheNativeText_AndKeepsThrowing()
    {
        using var reader = new BcsvReader();
        reader.Open(DamagedRecording());

        int rows = 0;
        var ex = Assert.Throws<BcsvException>(() =>
        {
            while (reader.ReadNext()) AssertRow(reader.Row, rows++);
        });
        Assert.InRange(rows, 1, Rows - 1);
        Assert.StartsWith("bcsv_reader_next: ", ex.Message);
        Assert.Equal(ex.Message, reader.ErrorMessage);

        // Not the end of the data and not another row, however often it is asked.
        for (int i = 0; i < 3; i++)
            Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => reader.ReadNext()).Message);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => reader.ReadBatch(10)).Message);

        // Random access to an intact packet still works, and changes nothing.
        Assert.True(reader.Read(0));
        AssertRow(reader.Row, 0);
        Assert.Throws<BcsvException>(() => reader.ReadNext());
    }

    [Fact]
    public void Foreach_OnADamagedPacket_Throws_AndDeliveredValuesStayValid()
    {
        using var reader = new BcsvReader();
        reader.Open(DamagedRecording());

        var ids = new List<int>();
        Assert.Throws<BcsvException>(() =>
        {
            foreach (var row in reader) ids.Add(row.GetInt32(0));
        });
        Assert.InRange(ids.Count, 1, Rows - 1);
        Assert.Equal(Enumerable.Range(0, ids.Count), ids);
    }

    [Fact]
    public void ReadBatch_OnADamagedPacket_Throws_AndKeepsThrowing()
    {
        using var reader = new BcsvReader();
        reader.Open(DamagedRecording());

        int rows = 0;
        var ex = Assert.Throws<BcsvException>(() =>
        {
            while (true)
            {
                using var batch = reader.ReadBatch(500);
                if (batch == null) break;
                rows += batch.RowCount;
            }
        });
        Assert.InRange(rows, 1, Rows - 1);
        Assert.Contains("bcsv_reader_read_columns", ex.Message);
        Assert.Throws<BcsvException>(() => reader.ReadBatch(500));
        Assert.Throws<BcsvException>(() => reader.ReadNext());
    }

    [Fact]
    public void ColumnarReadOfADamagedFile_Throws()
    {
        Assert.Throws<BcsvException>(() => BcsvColumns.ReadColumns(DamagedRecording()));
    }

    [Fact]
    public void ReadNext_WhereACrashCutTheFile_EndsAfterTheCompleteRows()
    {
        var path = Recording();
        var bytes = File.ReadAllBytes(path);
        File.WriteAllBytes(path, bytes.AsSpan(0, bytes.Length * 6 / 10).ToArray());

        using var reader = new BcsvReader();
        reader.Open(path);
        int rows = 0;
        while (reader.ReadNext()) AssertRow(reader.Row, rows++);
        Assert.Equal("", reader.ErrorMessage);
        Assert.Equal(reader.RowCount, rows);
        Assert.InRange(rows, 1, Rows - 1);
    }

    [Fact]
    public void ReadNext_WhereTheLastPacketOfACrashedFileIsDamaged_Throws()
    {
        var path = Recording();
        var bytes = File.ReadAllBytes(path);
        int footer = bytes.AsSpan().LastIndexOf("BIDX"u8);
        bytes[footer - 1] ^= 1;   // its checksum
        File.WriteAllBytes(path, bytes.AsSpan(0, footer).ToArray());

        using var reader = new BcsvReader();
        Assert.False(reader.TryOpen(path));
        reader.Open(path, rebuildFooter: true);   // the packets before
        int rows = 0;
        Assert.Throws<BcsvException>(() => { while (reader.ReadNext()) AssertRow(reader.Row, rows++); });
        Assert.InRange(rows, 1, Rows - 1);
    }

    [Fact]
    public void ReopeningAfterAFailure_ReadsAgain()
    {
        var damaged = DamagedRecording();
        using var reader = new BcsvReader();
        reader.Open(damaged);
        Assert.Throws<BcsvException>(() => { while (reader.ReadNext()) { } });

        Assert.False(reader.TryOpen(Recording()));   // refused: still open
        Assert.Throws<BcsvException>(() => reader.ReadNext());

        reader.Close();
        Assert.False(reader.TryOpen(TmpFile("absent.bcsv")));
        var ex = Assert.Throws<BcsvException>(() => reader.ReadNext());
        Assert.Contains("absent.bcsv", ex.Message);   // no longer the old failure

        reader.Open(Recording());
        Assert.Equal(Rows, reader.Count());
        Assert.Equal(string.Empty, reader.ErrorMessage);
    }

    [Fact]
    public void ACleanEnd_DoesNotThrow()
    {
        var path = Recording();
        using (var reader = new BcsvReader())
        {
            reader.Open(path);
            Assert.Equal(Rows, reader.Count());
            Assert.False(reader.ReadNext());
            Assert.False(reader.ReadNext());
            Assert.Null(reader.ReadBatch(10));
            Assert.Equal(string.Empty, reader.ErrorMessage);
            reader.Close();
            Assert.False(reader.ReadNext());
        }

        using (var reader = new BcsvReader())
        {
            reader.Open(path);
            using var sampler = new BcsvSampler(reader);
            Assert.Equal(Rows, sampler.Count());
            Assert.False(sampler.Next());
            Assert.False(sampler.Next());
        }
    }

    [Fact]
    public void ReadNext_WithoutAUsableFile_SaysWhy()
    {
        using var reader = new BcsvReader();
        Assert.False(reader.ReadNext());   // never opened: there is no data

        Assert.False(reader.TryOpen(TmpFile("absent.bcsv")));
        var ex = Assert.Throws<BcsvException>(() => reader.ReadNext());
        Assert.Contains("absent.bcsv", ex.Message);

        reader.Open(Recording());
        Assert.True(reader.ReadNext());
        reader.Dispose();
        Assert.Throws<BcsvException>(() => reader.ReadNext());
    }

    [Fact]
    public void ReadNext_AfterRandomAccess_IsNotTheEndOfTheData()
    {
        using var reader = new BcsvReader();
        reader.Open(Recording());
        Assert.True(reader.ReadNext());
        Assert.True(reader.Read(Rows / 2));
        var ex = Assert.Throws<BcsvException>(() => reader.ReadNext());
        Assert.Contains("read(index)", ex.Message);
        Assert.True(reader.Read(7));
        AssertRow(reader.Row, 7);

        reader.Close();
        reader.Open(Recording());
        Assert.Equal(Rows, reader.Count());
    }

    // ── BcsvSampler ─────────────────────────────────────────────────────

    [Theory]
    [InlineData(null, null)]
    [InlineData("X[0][0] >= 0", "X[0][0]")]
    public void Sampler_OnADamagedPacket_Throws_AndSoDoesItsReader(string? conditional, string? selection)
    {
        using var reader = new BcsvReader();
        reader.Open(DamagedRecording());
        using var sampler = new BcsvSampler(reader);
        if (conditional != null) sampler.SetConditional(conditional);
        if (selection != null) sampler.SetSelection(selection);

        int rows = 0;
        var ex = Assert.Throws<BcsvException>(() =>
        {
            foreach (var row in sampler) Assert.Equal(rows++, row.GetInt32(0));
        });
        Assert.InRange(rows, 1, Rows - 1);
        Assert.StartsWith("bcsv_sampler_next: ", ex.Message);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => sampler.Next()).Message);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => reader.ReadNext()).Message);
        Assert.Equal(ex.Message, reader.ErrorMessage);
    }

    [Fact]
    public void Sampler_WhoseExpressionFailsOnARow_Throws()
    {
        var path = TmpFile("zero.bcsv");
        using (var layout = IdAndText())
        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path);
            foreach (var id in new[] { 3, 2, 1, 0, 5 })
            {
                writer.Row.SetInt32(0, id);
                writer.Row.SetString(1, "x");
                writer.WriteRow();
            }
        }

        using var reader = new BcsvReader();
        reader.Open(path);
        using var sampler = new BcsvSampler(reader);
        sampler.SetConditional("100 / X[0][0] > 0");

        var ids = new List<int>();
        var ex = Assert.Throws<BcsvException>(() =>
        {
            while (sampler.Next()) ids.Add(sampler.Row.GetInt32(0));
        });
        Assert.Contains("division by zero", ex.Message);
        Assert.Equal(new[] { 3, 2, 1 }, ids);
        Assert.Throws<BcsvException>(() => sampler.Next());
    }

    [Fact]
    public void Sampler_Disposed_ThrowsAndLeavesItsReaderAlone()
    {
        using var reader = new BcsvReader();
        reader.Open(Recording());
        var sampler = new BcsvSampler(reader);
        sampler.Dispose();

        Assert.Throws<BcsvException>(() => sampler.Next());
        Assert.True(reader.ReadNext());
        AssertRow(reader.Row, 0);
    }

    [Fact]
    public void AClosedReader_HasNoOlderErrorToThrow()
    {
        var path = Recording();
        using var reader = new BcsvReader();

        reader.Open(path);
        Assert.False(reader.Read(Rows));   // out of range
        reader.Close();
        Assert.False(reader.ReadNext());
        Assert.Null(reader.ReadBatch(10));
        Assert.Equal(string.Empty, reader.ErrorMessage);

        reader.Open(path);
        Assert.False(reader.TryOpen(path));   // refused: already open
        reader.Close();
        Assert.False(reader.ReadNext());

        using var layout = IdAndText();
        using var csv = new BcsvCsvReader(layout);
        var text = TmpFile("one.csv");
        File.WriteAllText(text, "id,text\n7,a\n");
        csv.Open(text);
        Assert.False(csv.TryOpen(text));
        csv.Close();
        Assert.False(csv.ReadNext());
    }

    [Fact]
    public void EveryWayOfReading_AfterAFailedOpen_Throws()
    {
        using var reader = new BcsvReader();
        Assert.False(reader.TryOpen(TmpFile("absent.bcsv")));

        var ex = Assert.Throws<BcsvException>(() => reader.ReadBatch(10));
        Assert.Contains("absent.bcsv", ex.Message);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => reader.ReadNext()).Message);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => reader.Count()).Message);
        using var sampler = new BcsvSampler(reader);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => sampler.Next()).Message);

        reader.Close();
        Assert.False(reader.ReadNext());
    }

    // ── BcsvCsvReader ───────────────────────────────────────────────────

    [Fact]
    public void Csv_RecordThatCannotBeRead_Throws_AndKeepsThrowing()
    {
        var path = TmpFile("huge.csv");
        File.WriteAllText(path, "id,text\n0,a\n1,b\n2," + new string('x', MaxRowLength) + "\n3,c\n");

        using var layout = IdAndText();
        using var csv = new BcsvCsvReader(layout);
        csv.Open(path);
        var ids = new List<int>();
        var ex = Assert.Throws<BcsvException>(() =>
        {
            foreach (var row in csv) ids.Add(row.GetInt32(0));
        });
        Assert.Contains("MAX_ROW_LENGTH", ex.Message);
        Assert.Equal(new[] { 0, 1 }, ids);
        Assert.Equal(ex.Message, Assert.Throws<BcsvException>(() => csv.ReadNext()).Message);

        csv.Close();
        Assert.False(csv.ReadNext());   // closed: nothing to read
        Assert.False(csv.TryOpen(TmpFile("absent.csv")));
        Assert.Contains("absent.csv", Assert.Throws<BcsvException>(() => csv.ReadNext()).Message);
        File.WriteAllText(path, "id,text\n7,a\n");
        csv.Open(path);
        Assert.True(csv.ReadNext());
        Assert.False(csv.ReadNext());
    }

    /// <summary>The native channel still holds a warning at this end; it is no failure.</summary>
    [Theory]
    [InlineData("id,text\n0,a\nonly-one-cell\n2,c\n", new[] { 0, 2 })]   // line skipped
    [InlineData("id,text\n0,a\nnot-a-number,b\n", new[] { 0, 0 })]       // cell defaulted
    public void Csv_WarningsAreNotAFailure(string content, int[] expected)
    {
        var path = TmpFile("warn.csv");
        File.WriteAllText(path, content);

        using var layout = IdAndText();
        using var csv = new BcsvCsvReader(layout);
        csv.Open(path);
        var ids = new List<int>();
        foreach (var row in csv) ids.Add(row.GetInt32(0));
        Assert.Equal(expected, ids);
        Assert.False(csv.ReadNext());
    }

    [Fact]
    public void Csv_ReadNextAfterAFailedOpen_SaysWhy()
    {
        using var layout = IdAndText();
        using var csv = new BcsvCsvReader(layout);
        Assert.False(csv.ReadNext());   // never opened: there is no data

        Assert.False(csv.TryOpen(TmpFile("absent.csv")));
        var ex = Assert.Throws<BcsvException>(() => csv.ReadNext());
        Assert.Contains("absent.csv", ex.Message);
    }

    // ── Parity with the Unity binding ───────────────────────────────────

    [Fact]
    public void Layout_HasTheMembersTheUnityBindingHas()
    {
        using var layout = IdAndText();
        Assert.Equal(1, layout.ColumnCountByType(ColumnType.String));
        Assert.Equal(0, layout.ColumnCountByType(ColumnType.Double));
        Assert.True(layout.RowDataSize > 0);
        Assert.Equal("text", layout.GetColumnName(1));
        Assert.Equal(ColumnType.Int32, layout.GetColumnType(0));
        Assert.Equal(1, layout.GetColumnIndex("text"));
    }

    [Fact]
    public void Writer_WithoutALayout_ThrowsArgumentNullException()
    {
        Assert.Throws<ArgumentNullException>(() => new BcsvWriter(null!));
    }
}
