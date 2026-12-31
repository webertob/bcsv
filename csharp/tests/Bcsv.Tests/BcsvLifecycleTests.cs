// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System.Runtime.CompilerServices;
using Xunit;

namespace Bcsv.Tests;

/// <summary>
/// What the wrappers do around opening, closing and disposing: which layout they
/// hand out, what a failure says, and whether a file that could not be finished is
/// reported.
/// </summary>
public class BcsvLifecycleTests : IDisposable
{
    /// <summary>Accepts an open and refuses every write with ENOSPC (Linux only).</summary>
    private const string FullDisk = "/dev/full";

    private readonly string _tmpDir;

    public BcsvLifecycleTests()
    {
        _tmpDir = Path.Combine(Path.GetTempPath(), "bcsv_csharp_life_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(_tmpDir);
    }

    public void Dispose()
    {
        if (Directory.Exists(_tmpDir))
            Directory.Delete(_tmpDir, recursive: true);
    }

    private string TmpFile(string name) => Path.Combine(_tmpDir, name);

    private static BcsvLayout TwoColumns()
    {
        var layout = new BcsvLayout();
        layout.AddColumn("id", ColumnType.Int32).AddColumn("value", ColumnType.Double);
        return layout;
    }

    private string Recording(int rows = 5, FileFlags flags = FileFlags.BatchCompress)
    {
        var path = TmpFile("rec.bcsv");
        using var layout = TwoColumns();
        using var writer = new BcsvWriter(layout);
        writer.Open(path, overwrite: true, flags: flags);
        WriteRows(writer, rows);
        writer.Close();
        return path;
    }

    private static void WriteRows(BcsvWriter writer, int rows)
    {
        for (int i = 0; i < rows; i++)
        {
            writer.Row.SetInt32(0, i);
            writer.Row.SetDouble(1, i * 0.5);
            writer.WriteRow();
        }
    }

    // Stream files have no footer by design; Open refused them up to 1.5.26.
    [Fact]
    public void Open_ReadsAStreamFile()
    {
        using var reader = new BcsvReader();
        reader.Open(Recording(5, FileFlags.StreamMode));
        int rows = 0;
        while (reader.ReadNext()) rows++;
        Assert.Equal(5, rows);
    }

    // With rebuildFooter: false, TryOpen refused them up to 1.5.27, while Open read them.
    [Theory]
    [InlineData(false)]
    [InlineData(true)]
    public void TryOpen_ReadsAStreamFile(bool rebuildFooter)
    {
        using var reader = new BcsvReader();
        Assert.True(reader.TryOpen(Recording(5, FileFlags.StreamMode), rebuildFooter), reader.ErrorMessage);
        int rows = 0;
        while (reader.ReadNext()) rows++;
        Assert.Equal(5, rows);
    }

    // ── Layout ──────────────────────────────────────────────────────────

    [Fact]
    public void ReaderLayout_ReadBeforeOpen_IsEmptyAndDoesNotStick()
    {
        var path = Recording();
        using var reader = new BcsvReader();
        Assert.Equal(0, reader.Layout.ColumnCount);

        reader.Open(path);
        Assert.Equal(2, reader.Layout.ColumnCount);
        using var batch = reader.ReadBatch(10);
        Assert.NotNull(batch);
        Assert.Equal(5, batch!.RowCount);
        Assert.Equal(2, batch.ColumnCount);
    }

    [Theory]
    [InlineData("Open")]
    [InlineData("Open rebuild")]
    [InlineData("TryOpen")]
    [InlineData("TryOpen rebuild")]
    public void ReaderLayout_FirstReadAfterClose_ShowsTheFile(string how)
    {
        var path = Recording();
        using var reader = new BcsvReader();
        switch (how)
        {
            case "Open": reader.Open(path); break;
            case "Open rebuild": reader.Open(path, rebuildFooter: true); break;
            case "TryOpen": Assert.True(reader.TryOpen(path)); break;
            default: Assert.True(reader.TryOpen(path, rebuildFooter: true)); break;
        }
        reader.Close();

        Assert.Equal(2, reader.Layout.ColumnCount);
        Assert.Equal("value", reader.Layout[1].Name);
        Assert.Equal(ColumnType.Double, reader.Layout[1].Type);
    }

    [Fact]
    public void ReaderLayout_FollowsTheFileTheReaderHasOpen()
    {
        var first = Recording();
        var second = TmpFile("other.bcsv");
        using (var layout = new BcsvLayout())
        {
            layout.AddColumn("only", ColumnType.Bool);
            using var writer = new BcsvWriter(layout);
            writer.Open(second);
            writer.Close();
        }

        using var reader = new BcsvReader();
        reader.Open(first);
        Assert.Equal(2, reader.Layout.ColumnCount);
        reader.Close();
        reader.Open(second);
        Assert.Equal(1, reader.Layout.ColumnCount);
        Assert.Equal("only", reader.Layout[0].Name);
    }

    [Fact]
    public void Layouts_AfterDispose_AreEmptyRatherThanDangling()
    {
        var path = Recording();
        var reader = new BcsvReader();
        reader.Open(path);
        var sampler = new BcsvSampler(reader);
        sampler.SetSelection("X[0][1]");
        Assert.Equal(1, sampler.OutputLayout.ColumnCount);
        sampler.Dispose();
        reader.Dispose();
        Assert.Equal(0, sampler.OutputLayout.ColumnCount);
        Assert.Equal(0, reader.Layout.ColumnCount);

        using var layout = TwoColumns();
        var writer = new BcsvWriter(layout);
        Assert.Equal(2, writer.Layout.ColumnCount);
        writer.Dispose();
        Assert.Equal(0, writer.Layout.ColumnCount);
    }

    // ── What a failed open says ─────────────────────────────────────────

    [Fact]
    public void ReaderOpen_RefusedBeforeTheFile_SaysWhyAndNotAnOlderReason()
    {
        using var reader = new BcsvReader();
        var fresh = Assert.Throws<BcsvException>(() => reader.Open(null!));
        Assert.Contains("filename", fresh.Message);

        Assert.False(reader.TryOpen(TmpFile("absent.bcsv")));
        Assert.Contains("absent.bcsv", reader.ErrorMessage);

        var later = Assert.Throws<BcsvException>(() => reader.Open(null!, rebuildFooter: true));
        Assert.DoesNotContain("absent.bcsv", later.Message);
        Assert.Contains("filename", later.Message);
        Assert.DoesNotContain("absent.bcsv", reader.ErrorMessage);

        reader.Open(Recording());
        Assert.Equal(string.Empty, reader.ErrorMessage);
    }

    [Fact]
    public void WriterOpen_RefusedBeforeTheFile_SaysWhyAndNotAnOlderReason()
    {
        var existing = Recording();
        using var layout = TwoColumns();
        using var writer = new BcsvWriter(layout);
        var fresh = Assert.Throws<BcsvException>(() => writer.Open(null!));
        Assert.Contains("filename", fresh.Message);

        Assert.False(writer.TryOpen(existing, overwrite: false));
        var reason = writer.ErrorMessage;
        Assert.NotEqual(string.Empty, reason);

        var later = Assert.Throws<BcsvException>(() => writer.Open(null!));
        Assert.DoesNotContain(reason, later.Message);
        Assert.Contains("filename", later.Message);
        Assert.NotEqual(reason, writer.ErrorMessage);

        writer.Open(existing, overwrite: true);
        Assert.Equal(string.Empty, writer.ErrorMessage);
    }

    [Fact]
    public void ErrorMessage_OfAFailedReopen_GivesWayToALaterError()
    {
        var path = Recording();
        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.False(reader.TryOpen(null!));
        Assert.Contains("filename", reader.ErrorMessage);
        Assert.False(reader.Read(1_000_000));
        Assert.DoesNotContain("filename", reader.ErrorMessage);
        Assert.NotEqual(string.Empty, reader.ErrorMessage);
    }

    [Fact]
    public void ErrorMessage_TellsTheEndOfTheFileFromAFailure()
    {
        var path = Recording();
        using (var reader = new BcsvReader())
        {
            reader.Open(path);
            Assert.False(reader.TryOpen(null!));   // must not show up at the end
            int rows = 0;
            while (reader.ReadNext()) rows++;
            Assert.Equal(5, rows);
            Assert.Equal(string.Empty, reader.ErrorMessage);
        }

        path = Recording(flags: FileFlags.None);   // the default codec checks its only packet at open
        var bytes = File.ReadAllBytes(path);
        bytes[^70] ^= 0xFF;                        // in the only packet, in front of the footer
        File.WriteAllBytes(path, bytes);
        using (var reader = new BcsvReader())
        {
            reader.Open(path);
            var ex = Assert.Throws<BcsvException>(() => { while (reader.ReadNext()) { } });
            Assert.Equal(ex.Message, reader.ErrorMessage);
        }
    }

    [Fact]
    public void DisposedWrappers_SayWhyTheyRefuse()
    {
        var path = Recording();
        using var layout = TwoColumns();
        var writer = new BcsvWriter(layout);
        writer.Dispose();
        var ex = Assert.Throws<BcsvException>(() => writer.WriteRow());
        Assert.Matches("WriteRow failed: .+", ex.Message);

        var csv = new BcsvCsvWriter(layout);
        csv.Dispose();
        ex = Assert.Throws<BcsvException>(() => csv.Open(TmpFile("x.csv")));
        Assert.Matches("Failed to open CSV writer: .+", ex.Message);

        var reader = new BcsvReader();
        reader.Dispose();
        ex = Assert.Throws<BcsvException>(() => reader.Open(path));
        Assert.Matches("Failed to open: .+", ex.Message);
    }

    [Theory]
    [InlineData(12, 9)]
    [InlineData(9, 9)]
    [InlineData(0, 0)]
    public void WriterOpen_OutOfRangeSettings_AreClamped(int asked, int written)
    {
        var path = TmpFile("clamped.bcsv");
        using var layout = TwoColumns();
        using var writer = new BcsvWriter(layout);
        writer.Open(path, compression: asked, blockSizeKb: 0);
        Assert.Equal(written, writer.CompressionLevel);
        WriteRows(writer, 3);
        writer.Close();

        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(3, reader.RowCount);
        Assert.Equal(written, reader.CompressionLevel);
    }

    [Fact]
    public void ReaderOpen_WithoutFileIndex_NeedsNoRebuild()
    {
        var path = Recording(rows: 50, flags: FileFlags.BatchCompress | FileFlags.NoFileIndex);
        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(50, reader.RowCount);
        Assert.True(reader.ReadNext());
        Assert.Equal(0, reader.Row.GetInt32(0));
        Assert.True(reader.Read(41));
        Assert.Equal(41, reader.Row.GetInt32(0));
    }

    // ── A file that cannot be finished ──────────────────────────────────

    [Fact]
    public void WriterClose_OnAFullDisk_Throws()
    {
        if (!File.Exists(FullDisk)) return;
        using var layout = TwoColumns();
        using var writer = new BcsvWriter(layout);
        writer.Open(FullDisk, overwrite: true);
        WriteRows(writer, 10);

        var ex = Assert.Throws<BcsvException>(() => writer.Close());
        Assert.Matches("Close failed: .+", ex.Message);
        Assert.False(writer.IsOpen);
        writer.Close();   // reported once; the writer is closed

        // The writer is usable again.
        var path = TmpFile("after.bcsv");
        writer.Open(path);
        WriteRows(writer, 2);
        writer.Close();
        using var reader = new BcsvReader();
        reader.Open(path);
        Assert.Equal(2, reader.RowCount);
    }

    [Fact]
    public void WriterDispose_OnAFullDisk_DoesNotThrow()
    {
        if (!File.Exists(FullDisk)) return;
        using var layout = TwoColumns();
        var writer = new BcsvWriter(layout);
        writer.Open(FullDisk, overwrite: true);
        WriteRows(writer, 10);
        writer.Dispose();
    }

    [Fact]
    public void CsvWriterClose_OnAFullDisk_Throws()
    {
        if (!File.Exists(FullDisk)) return;
        using var layout = TwoColumns();
        using var writer = new BcsvCsvWriter(layout);
        writer.Open(FullDisk, overwrite: true);
        writer.Row.SetInt32(0, 1);
        writer.WriteRow();

        var ex = Assert.Throws<BcsvException>(() => writer.Close());
        Assert.Matches("CSV Close failed: .+", ex.Message);
        Assert.False(writer.IsOpen);
        writer.Close();   // reported once

        writer.Open(FullDisk, overwrite: true);
        writer.WriteRow();
        writer.Dispose();   // silent
    }

    [Fact]
    public void WriteColumns_OnAFullDisk_Throws()
    {
        if (!File.Exists(FullDisk)) return;
        using var layout = TwoColumns();
        var columns = new Dictionary<int, Array>
        {
            [0] = new[] { 1, 2, 3 },
            [1] = new[] { 1.0, 2.0, 3.0 },
        };
        Assert.Throws<BcsvException>(() =>
            BcsvColumns.WriteColumns(FullDisk, layout, columns, rowCount: 3, overwrite: true));
    }

    [Fact]
    public void Close_WithNothingToFinish_DoesNotThrow()
    {
        using var layout = TwoColumns();
        var writer = new BcsvWriter(layout);
        writer.Close();                                  // never opened
        writer.Open(TmpFile("twice.bcsv"));

        // An unrelated failure on this thread is not this writer's.
        using (var reader = new BcsvReader())
            Assert.False(reader.TryOpen(TmpFile("absent.bcsv")));

        writer.Close();
        writer.Close();
        writer.Dispose();
        writer.Close();

        var csv = new BcsvCsvWriter(layout);
        csv.Close();
        csv.Open(TmpFile("twice.csv"));
        csv.Close();
        csv.Close();
        csv.Dispose();
        csv.Close();
    }

    // ── Borrowed native memory ──────────────────────────────────────────
    // Rows and layouts point into the reader, writer or sampler that handed them
    // out, and a sampler reads through its reader. Once the owner is disposed, that
    // has to be an exception and not a read of freed memory.

    private BcsvReader OpenRecording()
    {
        var reader = new BcsvReader();
        reader.Open(Recording());
        return reader;
    }

    [Fact]
    public void Sampler_AfterItsReaderIsDisposed_Throws()
    {
        var reader = OpenRecording();
        using var sampler = new BcsvSampler(reader);
        Assert.True(sampler.Next());
        var row = sampler.Row;
        reader.Dispose();

        Assert.Throws<ObjectDisposedException>(() => sampler.Next());
        Assert.Throws<ObjectDisposedException>(() => sampler.SetConditional("X[0][0] > 1"));
        Assert.Throws<ObjectDisposedException>(() => sampler.SetSelection("X[0][0]"));
        Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
        Assert.Throws<ObjectDisposedException>(() => sampler.Row.GetInt32(0));
    }

    [Fact]
    public void SamplerRowsAndLayout_AfterTheSamplerIsDisposed()
    {
        using var reader = OpenRecording();

        var projecting = new BcsvSampler(reader);
        projecting.SetSelection("X[0][1]");
        Assert.True(projecting.Next());
        var projected = projecting.Row;
        var layout = projecting.OutputLayout;
        projecting.Dispose();
        Assert.Throws<ObjectDisposedException>(() => projected.GetDouble(0));
        Assert.Throws<ObjectDisposedException>(() => layout.ColumnName(0));

        // Without a selection the row is the reader's, which is still there.
        var filtering = new BcsvSampler(reader);
        Assert.True(filtering.Next());
        var passed = filtering.Row;
        filtering.Dispose();
        Assert.Equal(1, passed.GetInt32(0));   // the second row of the file
    }

    [Fact]
    public void Sampler_NewSelectionAfterNext_AppliesToTheNextRow()
    {
        using var reader = OpenRecording();
        using var sampler = new BcsvSampler(reader);
        sampler.SetSelection("X[0][1], X[0][0]");
        Assert.True(sampler.Next());
        Assert.Equal(0, sampler.Row.GetInt32(1));

        sampler.SetSelection("X[0][*]");
        Assert.Equal(0, sampler.SourceRowPos);
        Assert.True(sampler.Next());
        Assert.Equal(1, sampler.Row.GetInt32(0));   // the second row of the file
    }

    [Fact]
    public void Sampler_RowsEndWithANewExpression()
    {
        // Look-behind and no selection: the native row is part of the window, which
        // a new expression frees.
        using var reader = OpenRecording();
        using var sampler = new BcsvSampler(reader);
        foreach (var expression in new[] { "true", "nope" })
        {
            sampler.SetConditional("X[0][0] != X[-1][0]");
            Assert.True(sampler.Next());
            var row = sampler.Row;
            Assert.True(row.GetInt32(0) > 0);

            if (expression == "true") sampler.SetConditional(expression);
            else Assert.Throws<BcsvException>(() => sampler.SetConditional(expression));
            Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
            Assert.Throws<BcsvException>(() => sampler.Row.GetInt32(0));
            Assert.Equal(0, sampler.OutputLayout.ColumnCount);
        }
    }

    [Fact]
    public void Sampler_ReaderSaysWhyNextFailed()
    {
        var path = TmpFile("two_packets.bcsv");
        using (var layout = TwoColumns())
        using (var writer = new BcsvWriter(layout))
        {
            writer.Open(path, overwrite: true, flags: FileFlags.BatchCompress);
            WriteRows(writer, 200);
            writer.Flush();
            WriteRows(writer, 200);
        }
        foreach (var damaged in new[] { false, true })
        {
            if (damaged)
            {
                var bytes = File.ReadAllBytes(path);
                // Behind the header of the second (the last) packet.
                bytes[bytes.AsSpan().LastIndexOf("PKCT"u8) + 40] ^= 0x55;
                File.WriteAllBytes(path, bytes);
            }
            using var reader = new BcsvReader();
            reader.Open(path);
            using var sampler = new BcsvSampler(reader);
            int rows = 0;
            if (damaged) Assert.Throws<BcsvException>(() => { while (sampler.Next()) rows++; });
            else while (sampler.Next()) rows++;
            Assert.Equal(damaged ? 200 : 400, rows);
            Assert.Equal(damaged, reader.ErrorMessage != "");
        }
    }

    [Fact]
    public void Layout_RefusedColumn_Throws()
    {
        using var layout = TwoColumns();
        Assert.Throws<BcsvException>(() => layout.AddColumn("x", (ColumnType)256));
        Assert.Throws<BcsvException>(() => layout.SetColumnType(7, ColumnType.Bool));
        Assert.Equal(2, layout.ColumnCount);
    }

    [Fact]
    public void ReaderLayout_OfAnOpenReader_RefusesColumnChanges()
    {
        using var reader = OpenRecording();
        var layout = reader.Layout;
        var before = layout.ToArray();

        Assert.Throws<BcsvException>(() => layout.SetColumnType(0, ColumnType.Double));
        Assert.Throws<BcsvException>(() => layout.AddColumn("x", ColumnType.Bool));
        Assert.Throws<BcsvException>(() => layout.RemoveColumn(0));
        Assert.Throws<BcsvException>(() => layout.Clear());

        Assert.Equal(before, layout.ToArray());
        Assert.True(reader.ReadNext(), reader.ErrorMessage);
        using var copy = layout.Clone();
        copy.SetColumnName(0, "renamed");
        copy.RemoveColumn(1);
        Assert.Equal(1, copy.ColumnCount);
    }

    [Fact]
    public void ReaderRowAndLayout_AfterDispose_Throw()
    {
        var reader = OpenRecording();
        Assert.True(reader.ReadNext());
        var row = reader.Row;
        var layout = reader.Layout;
        reader.Dispose();

        Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
        Assert.Throws<ObjectDisposedException>(() => reader.Row.GetInt32(0));
        Assert.Throws<ObjectDisposedException>(() => { var n = layout.ColumnCount; });
        Assert.Throws<ObjectDisposedException>(() => layout.Clone());
        Assert.Equal(0, reader.Layout.ColumnCount);

        using var target = new BcsvWriter(TwoColumns());
        target.Open(TmpFile("copy.bcsv"));
        Assert.Throws<ObjectDisposedException>(() => target.Write(row));
    }

    [Fact]
    public void WriterAndCsvRows_AfterDispose_Throw()
    {
        using var columns = TwoColumns();

        var writer = new BcsvWriter(columns);
        var row = writer.Row;
        var layout = writer.Layout;
        writer.Dispose();
        Assert.Throws<ObjectDisposedException>(() => row.SetInt32(0, 1));
        Assert.Throws<ObjectDisposedException>(() => layout.ColumnName(0));

        var csvWriter = new BcsvCsvWriter(columns);
        csvWriter.Open(TmpFile("rows.csv"));
        var csvOut = csvWriter.Row;
        csvOut.SetInt32(0, 7);
        csvOut.SetDouble(1, 1.5);
        csvWriter.WriteRow();
        csvWriter.Dispose();
        Assert.Throws<ObjectDisposedException>(() => csvOut.SetInt32(0, 1));

        var csvReader = new BcsvCsvReader(columns);
        csvReader.Open(TmpFile("rows.csv"));
        Assert.True(csvReader.ReadNext());
        var csvIn = csvReader.Row;
        Assert.Equal(7, csvIn.GetInt32(0));
        csvReader.Dispose();
        Assert.Throws<ObjectDisposedException>(() => csvIn.GetInt32(0));
    }

    // Not inlined, so that no local of the test keeps the reader reachable.
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void BorrowFromDroppedReader(
        string path, bool takeLayout, out BcsvRow row, out BcsvLayout? layout, out WeakReference reader)
    {
        var dropped = new BcsvReader();
        dropped.Open(path);
        dropped.ReadNext();
        row = dropped.Row;
        layout = takeLayout ? dropped.Layout : null;
        reader = new WeakReference(dropped);
    }

    private static void Collect()
    {
        GC.Collect();
        GC.WaitForPendingFinalizers();
        GC.Collect();
    }

    [Fact]
    public void BorrowedLayout_KeepsAnUnreferencedReaderAlive()
    {
        BorrowFromDroppedReader(Recording(), true, out var row, out var layout, out var reader);
        Collect();

        Assert.True(reader.IsAlive);
        Assert.Equal(0, row.GetInt32(0));
        Assert.Equal("value", layout!.ColumnName(1));

        // The reader is still open; close it so that Windows can delete its file.
        ((BcsvReader)reader.Target!).Dispose();
    }

    [Fact]
    public void Row_OfAFinalizedReader_Throws()
    {
        BorrowFromDroppedReader(Recording(), false, out var row, out _, out var reader);
        Collect();

        Assert.False(reader.IsAlive);
        Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
    }

    [Fact]
    public void DefaultRow_IsRefusedByTheLibrary() =>
        Assert.Throws<BcsvException>(() => default(BcsvRow).GetInt32(0));

    private static void RequireUnmanaged<T>() where T : unmanaged { }

    // Callers may hold rows in BcsvRow*, stackalloc or NativeArray<BcsvRow>.
    [Fact]
    public void BcsvRow_IsUnmanaged() => RequireUnmanaged<BcsvRow>();   // checked by the compiler

    [Fact]
    public void StaleRow_StaysStaleWhenItsSlotIsTakenAgain()
    {
        var path = Recording();
        var first = new BcsvReader();
        first.Open(path);
        first.ReadNext();
        var stale = first.Row;
        first.Dispose();

        for (int i = 0; i < 50; i++)
        {
            using var next = new BcsvReader();
            next.Open(path);
            next.ReadNext();
            Assert.Equal(0, next.Row.GetInt32(0));
            Assert.Throws<ObjectDisposedException>(() => stale.GetInt32(0));
        }
    }

    [Fact]
    public void Rows_AreLentAndRevokedFromManyThreads()
    {
        var path = Recording();
        Parallel.For(0, 400, i =>
        {
            var reader = new BcsvReader();
            reader.Open(path);
            reader.ReadNext();
            var row = reader.Row;
            Assert.Equal(0, row.GetInt32(0));
            reader.Dispose();
            Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
        });
    }
}
