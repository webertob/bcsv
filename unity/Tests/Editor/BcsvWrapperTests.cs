// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Threading.Tasks;
using BCSV;
using NUnit.Framework;
using UnityEngine;
using UnityEngine.TestTools;

namespace BCSV.Tests
{
    /// <summary>
    /// What the wrappers do around opening, closing and disposing: which layout
    /// they hand out, what a failure says, and whether a file that could not be
    /// finished is reported. Twin of BcsvLifecycleTests in the NuGet package.
    /// </summary>
    public class BcsvWrapperTests
    {
        /// <summary>Accepts an open and refuses every write with ENOSPC (Linux only).</summary>
        private const string FullDisk = "/dev/full";

        private string _dir;

        [SetUp]
        public void SetUp()
        {
            _dir = Path.Combine(Path.GetTempPath(), "bcsv_unity_wrap_" + Guid.NewGuid().ToString("N").Substring(0, 8));
            Directory.CreateDirectory(_dir);
        }

        [TearDown]
        public void TearDown()
        {
            if (Directory.Exists(_dir)) Directory.Delete(_dir, true);
        }

        private string TmpFile(string name) => Path.Combine(_dir, name);

        private static BcsvLayout TwoColumns()
        {
            var layout = new BcsvLayout();
            layout.AddColumn("id", ColumnType.Int32).AddColumn("value", ColumnType.Double);
            return layout;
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

        private string Recording(int rows = 5, FileFlags flags = FileFlags.BatchCompress)
        {
            string path = TmpFile("rec.bcsv");
            using (var layout = TwoColumns())
            using (var writer = new BcsvWriter(layout))
            {
                writer.Open(path, overwrite: true, flags: flags);
                WriteRows(writer, rows);
                writer.Close();
            }
            return path;
        }

        private static void NeedsFullDisk()
        {
            if (!File.Exists(FullDisk)) Assert.Ignore("no " + FullDisk + " on this system");
        }

        // ── Layout ──────────────────────────────────────────────────────

        [Test]
        public void TheLayoutOfAnOpenReaderRefusesColumnChanges()
        {
            using var reader = new BcsvReader();
            reader.Open(Recording());
            var layout = reader.Layout;

            Assert.Throws<BcsvException>(() => layout.SetColumnType(0, ColumnType.Double));
            Assert.Throws<BcsvException>(() => layout.AddColumn("x", ColumnType.Bool));
            Assert.Throws<BcsvException>(() => layout.RemoveColumn(0));
            Assert.Throws<BcsvException>(() => layout.Clear());

            Assert.AreEqual(2, layout.ColumnCount);
            Assert.AreEqual("id", layout.ColumnName(0));
            Assert.AreEqual(ColumnType.Int32, layout.ColumnType(0));
            using var copy = layout.Clone();
            copy.SetColumnName(0, "renamed");
            copy.RemoveColumn(1);
            Assert.AreEqual(1, copy.ColumnCount);
        }

        [TestCase(false)]
        [TestCase(true)]
        public void TryOpenReadsAStreamFile(bool rebuildFooter)
        {
            using var reader = new BcsvReader();
            Assert.IsTrue(reader.TryOpen(Recording(5, FileFlags.StreamMode), rebuildFooter), reader.ErrorMessage);
            int rows = 0;
            while (reader.ReadNext()) rows++;
            Assert.AreEqual(5, rows);
        }

        [Test]
        public void ALayoutReadBeforeOpenIsEmptyAndDoesNotStick()
        {
            string path = Recording();
            using (var reader = new BcsvReader())
            {
                Assert.AreEqual(0, reader.Layout.ColumnCount);
                reader.Open(path);
                Assert.AreEqual(2, reader.Layout.ColumnCount);
                using (var batch = reader.ReadBatch(10))
                {
                    Assert.IsNotNull(batch);
                    Assert.AreEqual(5, batch.RowCount);
                    Assert.AreEqual(2, batch.ColumnCount);
                }
            }
        }

        [TestCase(false)]
        [TestCase(true)]
        public void ALayoutFirstReadAfterCloseShowsTheFile(bool tryOpen)
        {
            string path = Recording();
            using (var reader = new BcsvReader())
            {
                if (tryOpen) Assert.IsTrue(reader.TryOpen(path, rebuildFooter: true));
                else reader.Open(path);
                reader.Close();

                Assert.AreEqual(2, reader.Layout.ColumnCount);
                Assert.AreEqual("value", reader.Layout[1].Name);
            }
        }

        [Test]
        public void LayoutsOfDisposedObjectsAreEmptyRatherThanDangling()
        {
            var reader = new BcsvReader();
            reader.Open(Recording());
            Assert.AreEqual(2, reader.Layout.ColumnCount);
            reader.Dispose();
            Assert.AreEqual(0, reader.Layout.ColumnCount);

            using (var layout = TwoColumns())
            {
                var writer = new BcsvWriter(layout);
                Assert.AreEqual(2, writer.Layout.ColumnCount);
                writer.Dispose();
                Assert.AreEqual(0, writer.Layout.ColumnCount);
            }
        }

        // ── What a failed open says ─────────────────────────────────────

        [Test]
        public void AnOpenRefusedBeforeTheFileSaysWhyAndNotAnOlderReason()
        {
            using (var reader = new BcsvReader())
            {
                Assert.IsFalse(reader.TryOpen(TmpFile("absent.bcsv")));
                StringAssert.Contains("absent.bcsv", reader.ErrorMessage);

                var ex = Assert.Throws<BcsvException>(() => reader.Open(null));
                StringAssert.DoesNotContain("absent.bcsv", ex.Message);
                StringAssert.Contains("filename", ex.Message);
                StringAssert.DoesNotContain("absent.bcsv", reader.ErrorMessage);

                reader.Open(Recording());
                Assert.AreEqual(string.Empty, reader.ErrorMessage);
            }

            using (var layout = TwoColumns())
            using (var writer = new BcsvWriter(layout))
            {
                var ex = Assert.Throws<BcsvException>(() => writer.Open(null));
                StringAssert.Contains("filename", ex.Message);
            }
        }

        [Test]
        public void OutOfRangeWriterSettingsAreClamped()
        {
            string path = TmpFile("clamped.bcsv");
            using (var layout = TwoColumns())
            using (var writer = new BcsvWriter(layout))
            {
                writer.Open(path, compression: 12, blockSizeKb: 0);
                Assert.AreEqual(9, writer.CompressionLevel);
                WriteRows(writer, 3);
                writer.Close();
            }
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.AreEqual(3, reader.RowCount);
            }
        }

        [Test]
        public void AFileWithoutAnIndexOpensWithoutARebuild()
        {
            string path = Recording(50, FileFlags.BatchCompress | FileFlags.NoFileIndex);
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.AreEqual(50, reader.RowCount);
                Assert.IsTrue(reader.Read(41));
                Assert.AreEqual(41, reader.Row.GetInt32(0));
            }
        }

        [Test]
        public void SmallFloatsRoundTrip([Values("flat", "zoh", "delta", "delta_sparse")] string rowCodec)
        {
            string path = TmpFile("small_floats.bcsv");
            using (var layout = new BcsvLayout())
            {
                layout.AddColumn("h", ColumnType.Float16)
                      .AddColumn("a", ColumnType.Float8E4M3)
                      .AddColumn("b", ColumnType.Float8E5M2);
                using (var writer = new BcsvWriter(layout, rowCodec))
                {
                    writer.Open(path);
                    writer.Row.SetFloat16(0, 0.1f);
                    writer.Row.SetFloat8(1, 1e6f);
                    writer.Row.SetFloat8(2, -0.25f);
                    writer.WriteRow();
                }
            }
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.IsTrue(reader.ReadNext());
                Assert.AreEqual(0.0999755859375f, reader.Row.GetFloat16(0));
                Assert.IsTrue(float.IsNaN(reader.Row.GetFloat8(1)));
                Assert.AreEqual(-0.25f, reader.Row.GetFloat8(2));
                Assert.AreEqual(-0.25, reader.Row.GetDouble(2));
                Assert.Throws<BcsvException>(() => reader.Row.GetFloat8(0));
            }
            using (var data = BcsvColumns.ReadColumns(path))
            {
                Assert.AreEqual(new ushort[] { 0x2E66 }, data.GetColumn<ushort>(0));
                Assert.AreEqual(new byte[] { 0x7F }, data.GetColumn<byte>(1));
            }
        }

        [Test]
        public void UnknownColumnTypeIsRefused()
        {
            using (var layout = TwoColumns())
            {
                Assert.Throws<BcsvException>(() => layout.AddColumn("x", (ColumnType)15));
                Assert.Throws<BcsvException>(() => layout.SetColumnType(0, (ColumnType)15));
                Assert.AreEqual(2, layout.ColumnCount);
            }
        }

        [Test]
        public void ZstdRoundTrip()
        {
            string path = TmpFile("zstd.bcsv");
            const FileFlags zstd = FileFlags.BatchCompress | FileFlags.ZstdCompress;
            using (var layout = TwoColumns())
            using (var writer = new BcsvWriter(layout))
            {
                writer.Open(path, compression: 3, flags: zstd);
                WriteRows(writer, 50);
            }
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.AreEqual(zstd | FileFlags.DeltaEncoding, reader.FileFlags);
                Assert.IsTrue(reader.Read(41));
                Assert.AreEqual(41, reader.Row.GetInt32(0));
            }
        }

        [Test]
        public void DeltaSparseRoundTrip()
        {
            string path = TmpFile("delta_sparse.bcsv");
            using (var layout = TwoColumns())
            {
                using (var writer = new BcsvWriter(layout, "delta_sparse"))
                {
                    writer.Open(path);
                    WriteRows(writer, 50);
                }
                Assert.Throws<ArgumentException>(() => new BcsvWriter(layout, "Delta"));
            }
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.AreEqual(FileFlags.BatchCompress | FileFlags.DeltaSparse, reader.FileFlags);
                Assert.IsTrue(reader.Read(41));
                Assert.AreEqual(41, reader.Row.GetInt32(0));
            }
        }

        /// <summary>A recording whose writer was never closed is no error.</summary>
        [Test]
        public void AnInterruptedRecordingIsReadUpToItsLastCompleteRow()
        {
            foreach (var flags in new[] { FileFlags.BatchCompress, FileFlags.None, FileFlags.StreamMode })
            {
                string path = Recording(50000, flags);
                byte[] bytes = File.ReadAllBytes(path);
                Array.Resize(ref bytes, bytes.Length * 2 / 3);
                File.WriteAllBytes(path, bytes);
                using (var reader = new BcsvReader())
                {
                    Assert.IsTrue(reader.TryOpen(path), reader.ErrorMessage);
                    int rows = 0;
                    while (reader.ReadNext()) Assert.AreEqual(rows++, reader.Row.GetInt32(0));
                    Assert.AreEqual("", reader.ErrorMessage);
                    Assert.AreEqual(rows, reader.RowCount);
                    Assert.Less(rows, 50000);
                    // The batch file is a single packet, one compressed block: cut, it has no rows.
                    if (flags == FileFlags.BatchCompress) Assert.AreEqual(0, rows);
                    else Assert.Greater(rows, 0);
                    using (var data = BcsvColumns.ReadColumns(path))
                        Assert.AreEqual(rows, data.RowCount);
                }
            }
        }

        // ── Strings ─────────────────────────────────────────────────────

        [Test]
        public void StringsWithANulOrWithoutUtf8ReadInTheirRows()
        {
            // From the C++ writer, because C# cannot write these: "a\0b", "x\xFFy", "z".
            string path = TmpFile("nul.bcsv");
            File.WriteAllBytes(path, Convert.FromBase64String(
                "QkNTVsu7NWsAAAAAAQUcARAAAQAAAAEACwEAc1BLQ1QAAAAAAAAAAKQov7g4YAEDAGEAYjhgAQMAeP95KEAB" +
                "AQB6/P///wFgSKlKlPnCQUJJRFgcAAAAAAAAAAAAAAAAAAAARUlEWCwAAAADAAAAAAAAALasVpcMVSuv"));
            var expected = new[] { "a", "x\uFFFDy", "z" };

            using (var columns = BcsvColumns.ReadColumns(path))
                CollectionAssert.AreEqual(expected, columns.GetStringColumn(0));

            using var reader = new BcsvReader();
            reader.Open(path);
            foreach (var value in expected)
            {
                Assert.IsTrue(reader.ReadNext(), reader.ErrorMessage);
                Assert.AreEqual(value, reader.Row.GetString(0));
            }
        }

        // ── A file that cannot be finished ──────────────────────────────

        [Test]
        public void ClosingAWriterOnAFullDiskThrowsAndDisposingItDoesNot()
        {
            NeedsFullDisk();
            using (var layout = TwoColumns())
            {
                var writer = new BcsvWriter(layout);
                writer.Open(FullDisk, overwrite: true);
                WriteRows(writer, 10);
                Assert.Throws<BcsvException>(() => writer.Close());
                Assert.IsFalse(writer.IsOpen);
                Assert.DoesNotThrow(() => writer.Close(), "reported once");
                writer.Dispose();

                var silent = new BcsvWriter(layout);
                silent.Open(FullDisk, overwrite: true);
                WriteRows(silent, 10);
                Assert.DoesNotThrow(() => silent.Dispose());

                var columns = new Dictionary<int, Array>
                {
                    [0] = new[] { 1, 2, 3 },
                    [1] = new[] { 1.0, 2.0, 3.0 },
                };
                Assert.Throws<BcsvException>(() => BcsvColumns.WriteColumns(
                    FullDisk, layout, columns, rowCount: 3, overwrite: true));

                using (var csv = new BcsvCsvWriter(layout))
                {
                    csv.Open(FullDisk, overwrite: true);
                    csv.Row.SetInt32(0, 1);
                    csv.WriteRow();
                    Assert.Throws<BcsvException>(() => csv.Close());
                    Assert.DoesNotThrow(() => csv.Close(), "reported once");
                }
            }
        }

        [Test]
        public void ClosingWithNothingToFinishDoesNotThrow()
        {
            using (var layout = TwoColumns())
            {
                var writer = new BcsvWriter(layout);
                writer.Close();                          // never opened
                writer.Open(TmpFile("twice.bcsv"));

                // An unrelated failure on this thread is not this writer's.
                using (var reader = new BcsvReader())
                    Assert.IsFalse(reader.TryOpen(TmpFile("absent.bcsv")));

                Assert.DoesNotThrow(() => writer.Close());
                Assert.DoesNotThrow(() => writer.Close());
                writer.Dispose();
                Assert.DoesNotThrow(() => writer.Close());
            }
        }

        /// <summary>
        /// A recording cut short by a full disk used to end with the ordinary
        /// "wrote N rows" message.
        /// </summary>
        [Test]
        public void ARecordingThatCannotBeFinishedIsReported()
        {
            NeedsFullDisk();
            var go = new GameObject("recorder");
            var errors = new List<string>();
            Application.LogCallback collect = (text, stack, type) =>
            {
                if (type == LogType.Error) errors.Add(text);
            };
            try
            {
                var rec = go.AddComponent<BcsvRecorder>();
                rec.recordOnStart = false;
                rec.pacing = BcsvRecorder.Pacing.External;
                rec.outputPath = FullDisk;
                rec.Track("x", () => 1.0f);
                Assert.IsTrue(rec.BeginRecording());
                for (int i = 0; i < 10; i++) rec.Advance(0.001f);

                LogAssert.ignoreFailingMessages = true;
                Application.logMessageReceived += collect;
                Assert.DoesNotThrow(() => rec.EndRecording());
                Assert.IsFalse(rec.IsRecording);
            }
            finally
            {
                Application.logMessageReceived -= collect;
                LogAssert.ignoreFailingMessages = false;
                UnityEngine.Object.DestroyImmediate(go);
            }
            Assert.AreEqual(1, errors.Count, string.Join("\n", errors));
            StringAssert.Contains("could not finish", errors[0]);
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

        [Test]
        public void Sampler_AfterItsReaderIsDisposed_Throws()
        {
            var reader = OpenRecording();
            using var sampler = new BcsvSampler(reader);
            Assert.IsTrue(sampler.Next());
            var row = sampler.Row;
            reader.Dispose();

            Assert.Throws<ObjectDisposedException>(() => sampler.Next());
            Assert.Throws<ObjectDisposedException>(() => sampler.SetConditional("X[0][0] > 1"));
            Assert.Throws<ObjectDisposedException>(() => sampler.SetSelection("X[0][0]"));
            Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
            Assert.Throws<ObjectDisposedException>(() => sampler.Row.GetInt32(0));
        }

        [Test]
        public void SamplerRowsAndLayout_AfterTheSamplerIsDisposed()
        {
            using var reader = OpenRecording();

            var projecting = new BcsvSampler(reader);
            projecting.SetSelection("X[0][1]");
            Assert.IsTrue(projecting.Next());
            var projected = projecting.Row;
            var layout = projecting.OutputLayout;
            projecting.Dispose();
            Assert.Throws<ObjectDisposedException>(() => projected.GetDouble(0));
            Assert.Throws<ObjectDisposedException>(() => layout.ColumnName(0));

            // Without a selection the row is the reader's, which is still there.
            var filtering = new BcsvSampler(reader);
            Assert.IsTrue(filtering.Next());
            var passed = filtering.Row;
            filtering.Dispose();
            Assert.AreEqual(1, passed.GetInt32(0));   // the second row of the file
        }

        [Test]
        public void ReaderRowAndLayout_AfterDispose_Throw()
        {
            var reader = OpenRecording();
            Assert.IsTrue(reader.ReadNext());
            var row = reader.Row;
            var layout = reader.Layout;
            reader.Dispose();

            Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
            Assert.Throws<ObjectDisposedException>(() => reader.Row.GetInt32(0));
            Assert.Throws<ObjectDisposedException>(() => { var n = layout.ColumnCount; });
            Assert.Throws<ObjectDisposedException>(() => layout.Clone());
            Assert.AreEqual(0, reader.Layout.ColumnCount);

            using var target = new BcsvWriter(TwoColumns());
            target.Open(TmpFile("copy.bcsv"));
            Assert.Throws<ObjectDisposedException>(() => target.Write(row));
        }

        [Test]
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
            Assert.IsTrue(csvReader.ReadNext());
            var csvIn = csvReader.Row;
            Assert.AreEqual(7, csvIn.GetInt32(0));
            csvReader.Dispose();
            Assert.Throws<ObjectDisposedException>(() => csvIn.GetInt32(0));
        }

        // Not inlined, so that no local of the test keeps the reader reachable.
        [MethodImpl(MethodImplOptions.NoInlining)]
        private static void BorrowFromDroppedReader(
            string path, bool takeLayout, out BcsvRow row, out BcsvLayout layout, out WeakReference reader)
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

        [Test]
        public void BorrowedLayout_KeepsAnUnreferencedReaderAlive()
        {
            BorrowFromDroppedReader(Recording(), true, out var row, out var layout, out var reader);
            Collect();

            Assert.IsTrue(reader.IsAlive);
            Assert.AreEqual(0, row.GetInt32(0));
            Assert.AreEqual("value", layout.ColumnName(1));

            // The reader is still open; close it so that Windows can delete its file.
            ((BcsvReader)reader.Target).Dispose();
        }

        [Test]
        public void Row_OfAFinalizedReader_Throws()
        {
            BorrowFromDroppedReader(Recording(), false, out var row, out _, out var reader);
            Collect();

            if (reader.IsAlive) Assert.AreEqual(0, row.GetInt32(0));   // conservative collector
            else Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
        }

        [Test]
        public void DefaultRow_IsRefusedByTheLibrary() =>
            Assert.Throws<BcsvException>(() => default(BcsvRow).GetInt32(0));

        private static void RequireUnmanaged<T>() where T : unmanaged { }

        // Callers may hold rows in BcsvRow*, stackalloc or NativeArray<BcsvRow>.
        [Test]
        public void BcsvRow_IsUnmanaged() => RequireUnmanaged<BcsvRow>();   // checked by the compiler

        [Test]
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
                Assert.AreEqual(0, next.Row.GetInt32(0));
                Assert.Throws<ObjectDisposedException>(() => stale.GetInt32(0));
            }
        }

        [Test]
        public void Rows_AreLentAndRevokedFromManyThreads()
        {
            var path = Recording();
            Parallel.For(0, 400, i =>
            {
                var reader = new BcsvReader();
                reader.Open(path);
                reader.ReadNext();
                var row = reader.Row;
                Assert.AreEqual(0, row.GetInt32(0));
                reader.Dispose();
                Assert.Throws<ObjectDisposedException>(() => row.GetInt32(0));
            });
        }
    }
}
