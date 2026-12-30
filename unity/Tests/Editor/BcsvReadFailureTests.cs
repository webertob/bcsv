// Copyright (c) 2025-2026 Tobias Weber. Licensed under the MIT License.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text.RegularExpressions;
using BCSV;
using NUnit.Framework;
using UnityEngine;
using UnityEngine.TestTools;

namespace BCSV.Tests
{
    /// <summary>
    /// A row or packet that cannot be read throws; <c>false</c> and the end of a
    /// loop mean the end of the data only. Twin of BcsvReadFailureTests in the
    /// NuGet package.
    /// </summary>
    public class BcsvReadFailureTests
    {
        private const int Rows = 20000;
        private const int MaxRowLength = (1 << 24) - 2;   // bcsv::MAX_ROW_LENGTH

        private string _dir;

        [SetUp]
        public void SetUp()
        {
            _dir = Path.Combine(Path.GetTempPath(), "bcsv_unity_fail_" + Guid.NewGuid().ToString("N").Substring(0, 8));
            Directory.CreateDirectory(_dir);
        }

        [TearDown]
        public void TearDown()
        {
            if (Directory.Exists(_dir)) Directory.Delete(_dir, true);
        }

        private string TmpFile(string name) => Path.Combine(_dir, name);

        private static BcsvLayout IdAndText()
        {
            var layout = new BcsvLayout();
            layout.AddColumn("id", ColumnType.Int32).AddColumn("text", ColumnType.String);
            return layout;
        }

        /// <summary>Several 64 KiB packets, each checked before its first row is decoded.</summary>
        private string Recording(string name = "good.bcsv")
        {
            string path = TmpFile(name);
            using (var layout = IdAndText())
            using (var writer = new BcsvWriter(layout))
            {
                writer.Open(path, overwrite: true, blockSizeKb: 64);
                for (int i = 0; i < Rows; i++)
                {
                    writer.Row.SetInt32(0, i);
                    writer.Row.SetString(1, "row-" + (i * 7919L % 100003));
                    writer.WriteRow();
                }
                writer.Close();
            }
            return path;
        }

        /// <summary>A recording with a packet in the middle overwritten.</summary>
        private string DamagedRecording()
        {
            string path = Recording("damaged.bcsv");
            byte[] bytes = File.ReadAllBytes(path);
            for (int i = bytes.Length / 2; i < bytes.Length / 2 + 8; i++) bytes[i] ^= 0xFF;
            File.WriteAllBytes(path, bytes);
            return path;
        }

        [Test]
        public void ReadNextThrowsOnADamagedPacketAndKeepsThrowing()
        {
            using (var reader = new BcsvReader())
            {
                reader.Open(DamagedRecording());

                int rows = 0;
                var ex = Assert.Throws<BcsvException>(() =>
                {
                    while (reader.ReadNext()) Assert.AreEqual(rows++, reader.Row.GetInt32(0));
                });
                Assert.Greater(rows, 0);
                Assert.Less(rows, Rows);
                StringAssert.StartsWith("bcsv_reader_next: ", ex.Message);
                Assert.AreEqual(ex.Message, reader.ErrorMessage);
                Assert.Throws<BcsvException>(() => reader.ReadNext());
                Assert.Throws<BcsvException>(() => reader.ReadBatch(10));

                reader.Close();
                Assert.IsFalse(reader.TryOpen(TmpFile("absent.bcsv")));
                var later = Assert.Throws<BcsvException>(() => reader.ReadNext());
                StringAssert.Contains("absent.bcsv", later.Message);   // no longer the old failure

                reader.Open(Recording());
                Assert.IsTrue(reader.ReadNext());
            }
        }

        [Test]
        public void ReadNextAfterRandomAccessIsNotTheEndOfTheData()
        {
            using (var reader = new BcsvReader())
            {
                reader.Open(Recording());
                Assert.IsTrue(reader.ReadNext());
                Assert.IsTrue(reader.Read(Rows / 2));
                var ex = Assert.Throws<BcsvException>(() => reader.ReadNext());
                StringAssert.Contains("read(index)", ex.Message);
                Assert.IsTrue(reader.Read(7));
                Assert.AreEqual(7, reader.Row.GetInt32(0));
            }
        }

        [Test]
        public void ForeachAndSamplerThrowOnADamagedPacket()
        {
            string path = DamagedRecording();
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                var ids = new List<int>();
                Assert.Throws<BcsvException>(() =>
                {
                    foreach (var row in reader) ids.Add(row.GetInt32(0));
                });
                Assert.Greater(ids.Count, 0);
                Assert.AreEqual(ids.Count - 1, ids[ids.Count - 1]);
            }

            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                using (var sampler = new BcsvSampler(reader))
                {
                    var ex = Assert.Throws<BcsvException>(() =>
                    {
                        foreach (var row in sampler) { }
                    });
                    StringAssert.StartsWith("bcsv_sampler_next: ", ex.Message);
                    Assert.Throws<BcsvException>(() => sampler.Next());
                    Assert.Throws<BcsvException>(() => reader.ReadNext());
                }
            }
        }

        [Test]
        public void ACleanEndDoesNotThrow()
        {
            string path = Recording();
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                int rows = 0;
                foreach (var row in reader) rows++;
                Assert.AreEqual(Rows, rows);
                Assert.IsFalse(reader.ReadNext());
                Assert.IsNull(reader.ReadBatch(10));
                Assert.AreEqual(string.Empty, reader.ErrorMessage);
            }

            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                using (var sampler = new BcsvSampler(reader))
                {
                    int rows = 0;
                    foreach (var row in sampler) rows++;
                    Assert.AreEqual(Rows, rows);
                    Assert.IsFalse(sampler.Next());
                }
            }
        }

        [Test]
        public void ADisposedSamplerLeavesItsReaderAlone()
        {
            using (var reader = new BcsvReader())
            {
                reader.Open(Recording());
                var sampler = new BcsvSampler(reader);
                sampler.Dispose();

                Assert.Throws<BcsvException>(() => sampler.Next());
                Assert.IsTrue(reader.ReadNext());
                Assert.AreEqual(0, reader.Row.GetInt32(0));
            }
        }

        [Test]
        public void AClosedReaderHasNoOlderErrorToThrow()
        {
            string path = Recording();
            using (var reader = new BcsvReader())
            {
                reader.Open(path);
                Assert.IsFalse(reader.Read(Rows));   // out of range
                reader.Close();
                Assert.IsFalse(reader.ReadNext());
                Assert.IsNull(reader.ReadBatch(10));
                Assert.AreEqual(string.Empty, reader.ErrorMessage);

                reader.Open(path);
                Assert.IsFalse(reader.TryOpen(path));   // refused: already open
                reader.Close();
                Assert.IsFalse(reader.ReadNext());
            }

            string text = TmpFile("one.csv");
            File.WriteAllText(text, "id,text\n7,a\n");
            using (var layout = IdAndText())
            using (var csv = new BcsvCsvReader(layout))
            {
                csv.Open(text);
                Assert.IsFalse(csv.TryOpen(text));
                csv.Close();
                Assert.IsFalse(csv.ReadNext());
            }
        }

        [Test]
        public void EveryWayOfReadingAfterAFailedOpenThrows()
        {
            using (var reader = new BcsvReader())
            {
                Assert.IsFalse(reader.TryOpen(TmpFile("absent.bcsv")));

                var ex = Assert.Throws<BcsvException>(() => reader.ReadBatch(10));
                StringAssert.Contains("absent.bcsv", ex.Message);
                Assert.AreEqual(ex.Message, Assert.Throws<BcsvException>(() => reader.ReadNext()).Message);
                using (var sampler = new BcsvSampler(reader))
                    Assert.Throws<BcsvException>(() => sampler.Next());
            }
        }

        [Test]
        public void CsvRecordThatCannotBeReadThrows()
        {
            string path = TmpFile("huge.csv");
            File.WriteAllText(path, "id,text\n0,a\n1,b\n2," + new string('x', MaxRowLength) + "\n3,c\n");

            using (var layout = IdAndText())
            using (var csv = new BcsvCsvReader(layout))
            {
                csv.Open(path);
                var ids = new List<int>();
                var ex = Assert.Throws<BcsvException>(() =>
                {
                    foreach (var row in csv) ids.Add(row.GetInt32(0));
                });
                StringAssert.Contains("MAX_ROW_LENGTH", ex.Message);
                CollectionAssert.AreEqual(new[] { 0, 1 }, ids);
                Assert.Throws<BcsvException>(() => csv.ReadNext());
            }
        }

        [Test]
        public void CsvWarningsAreNotAFailure()
        {
            string path = TmpFile("warn.csv");
            File.WriteAllText(path, "id,text\n0,a\nonly-one-cell\n2,c\nnot-a-number,d\n");

            using (var layout = IdAndText())
            using (var csv = new BcsvCsvReader(layout))
            {
                csv.Open(path);
                var ids = new List<int>();
                foreach (var row in csv) ids.Add(row.GetInt32(0));
                CollectionAssert.AreEqual(new[] { 0, 2, 0 }, ids);
                Assert.IsFalse(csv.ReadNext());
            }
        }

        /// <summary>The player addresses rows by index, so a damaged one stops it without an exception.</summary>
        [Test]
        public void ThePlayerStopsOnADamagedPacketAndSaysSo()
        {
            var go = new GameObject("player");
            try
            {
                var player = go.AddComponent<BcsvPlayer>();
                player.playOnStart = false;
                player.pacing = BcsvPlayer.Pacing.External;
                player.inputPath = DamagedRecording();

                int presented = 0;
                player.BindInt32("id", v => presented++);
                Assert.IsTrue(player.BeginPlayback());

                LogAssert.Expect(LogType.Error, new Regex("could not read row"));
                int steps = 0;
                while (player.Trigger()) steps++;
                Assert.AreEqual(presented, steps);
                Assert.Greater(steps, 0);
                Assert.Less(steps, Rows);
                Assert.IsFalse(player.IsPlaying);
                Assert.AreEqual(1, player.FailedRows);

                LogAssert.Expect(LogType.Error, new Regex("could not present 1"));
                player.EndPlayback();
            }
            finally { UnityEngine.Object.DestroyImmediate(go); }
        }

        [Test]
        public void TheMembersBothBindingsHave()
        {
            using (var layout = IdAndText())
            {
                Assert.AreEqual(1, layout.ColumnCountByType(ColumnType.String));
                Assert.Greater(layout.RowDataSize, 0);
                Assert.AreEqual("text", layout.GetColumnName(1));
            }
            Assert.Throws<ArgumentNullException>(() => new BcsvWriter(null));
        }
    }
}
