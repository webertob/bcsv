/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#include <gtest/gtest.h>
#include <sstream>
#include <bcsv/file_footer.h>

using namespace bcsv;

class FileFooterTest : public ::testing::Test {
protected:
    void SetUp() override {}
    void TearDown() override {}
};

// Test: PacketIndexEntry size validation
TEST_F(FileFooterTest, PacketIndexEntrySize) {
    EXPECT_EQ(sizeof(PacketIndexEntry), 16);
}

// Test: PacketIndexEntry construction
TEST_F(FileFooterTest, PacketIndexEntryConstruction) {
    PacketIndexEntry entry1;
    EXPECT_EQ(entry1.byte_offset, 0);
    EXPECT_EQ(entry1.first_row, 0);
    
    PacketIndexEntry entry2(1000, 5000);
    EXPECT_EQ(entry2.byte_offset, 1000);
    EXPECT_EQ(entry2.first_row, 5000);
}

// Test: FileFooter default construction
TEST_F(FileFooterTest, DefaultConstruction) {
    FileFooter footer;
    
    EXPECT_EQ(footer.packetIndex().size(), 0);
    EXPECT_EQ(footer.rowCount(), 0);
}

// Test: Adding packets to index
TEST_F(FileFooterTest, AddPackets) {
    FileFooter footer;
    
    footer.addPacketEntry(100, 0);
    footer.addPacketEntry(5000, 1000);
    footer.addPacketEntry(10000, 2000);
    
    EXPECT_EQ(footer.packetIndex().size(), 3);
    
    EXPECT_EQ(footer.packetIndex()[0].byte_offset, 100);
    EXPECT_EQ(footer.packetIndex()[0].first_row, 0);
    
    EXPECT_EQ(footer.packetIndex()[1].byte_offset, 5000);
    EXPECT_EQ(footer.packetIndex()[1].first_row, 1000);
    
    EXPECT_EQ(footer.packetIndex()[2].byte_offset, 10000);
    EXPECT_EQ(footer.packetIndex()[2].first_row, 2000);
}

// Test: Setting and getting properties
TEST_F(FileFooterTest, SetGetProperties) {
    FileFooter footer;
    
    footer.rowCount() = 12345;
    EXPECT_EQ(footer.rowCount(), 12345);
}

// Test: Calculate size
TEST_F(FileFooterTest, CalculateSize) {
    FileFooter index;
    
    // Empty index: 4 (BIDX) + 4 (EIDX) + 4 (offset) + 8 (rows) + 8 (index checksum) = 28 bytes
    EXPECT_EQ(index.encodedSize(), 28);
    
    // Add 1 packet: 28 + 16 = 44 bytes
    index.addPacketEntry(100, 0);
    EXPECT_EQ(index.encodedSize(), 44);
    
    // Add 2 more packets: 28 + 48 = 76 bytes
    index.addPacketEntry(5000, 1000);
    index.addPacketEntry(10000, 2000);
    EXPECT_EQ(index.encodedSize(), 76);
}

// Test: Clear index
TEST_F(FileFooterTest, Clear) {
    FileFooter footer;
    
    footer.addPacketEntry(100, 0);
    footer.addPacketEntry(5000, 1000);
    footer.rowCount() = 2000;
    
    EXPECT_EQ(footer.packetIndex().size(), 2);
    EXPECT_EQ(footer.rowCount(), 2000);
    
    footer.clear();
    
    EXPECT_EQ(footer.packetIndex().size(), 0);
    EXPECT_EQ(footer.rowCount(), 0);
}

// Test: Write and read empty index
TEST_F(FileFooterTest, WriteReadEmptyIndex) {
    FileFooter original;
    original.rowCount() = 0;
    
    // Write to stream
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    // Position stream at footer for reading (clear state first)
    stream.clear();  // Clear any error flags
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    
    // Read back
    FileFooter copy;
    EXPECT_TRUE(copy.read(stream));
    
    EXPECT_EQ(copy.packetIndex().size(), 0);
    EXPECT_EQ(copy.rowCount(), 0);
}

// Test: Write and read index with packets
TEST_F(FileFooterTest, WriteReadWithPackets) {
    FileFooter original;
    
    original.addPacketEntry(100, 0);
    original.addPacketEntry(5000, 1000);
    original.addPacketEntry(10000, 2000);
    original.addPacketEntry(15000, 3000);
    original.rowCount() = 4000;
    
    // Write to stream
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    // Position stream at footer for reading (clear state first)
    stream.clear();
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    
    // Read back
    FileFooter copy;
    EXPECT_TRUE(copy.read(stream));
    
    // Verify packet count and properties
    EXPECT_EQ(copy.packetIndex().size(), 4);
    EXPECT_EQ(copy.rowCount(), 4000);
    
    // Verify packet entries
    EXPECT_EQ(copy.packetIndex()[0].byte_offset, 100);
    EXPECT_EQ(copy.packetIndex()[0].first_row, 0);
    
    EXPECT_EQ(copy.packetIndex()[1].byte_offset, 5000);
    EXPECT_EQ(copy.packetIndex()[1].first_row, 1000);
    
    EXPECT_EQ(copy.packetIndex()[2].byte_offset, 10000);
    EXPECT_EQ(copy.packetIndex()[2].first_row, 2000);
    
    EXPECT_EQ(copy.packetIndex()[3].byte_offset, 15000);
    EXPECT_EQ(copy.packetIndex()[3].first_row, 3000);
}

// Test: hasValidIndex with valid index
TEST_F(FileFooterTest, HasValidIndexTrue) {
    FileFooter index;
    index.addPacketEntry(100, 0);
    index.rowCount() = 1000;

    std::stringstream stream;
    EXPECT_TRUE(index.write(stream));
    
    // Reset stream to beginning and clear state
    stream.clear();
    stream.seekg(0);
    
    // Read back
    FileFooter copy;
    EXPECT_TRUE(copy.read(stream));
    EXPECT_TRUE(copy.hasValidIndex());
}

// Test: hasValidIndex with no index
TEST_F(FileFooterTest, HasValidIndexFalse) {
    std::stringstream stream;
    stream << "Some random data without an index";
    
    stream.seekg(0);
    FileFooter footer;
    EXPECT_FALSE(footer.read(stream));
    EXPECT_FALSE(footer.hasValidIndex());
}

// Test: Read with corrupted start magic
TEST_F(FileFooterTest, ReadCorruptedStartMagic) {
    FileFooter original;
    original.addPacketEntry(100, 0);
    original.rowCount() = 1000;
    
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    // Corrupt the start magic
    stream.clear();  // Clear state
    stream.seekp(0);
    stream.write("XXXX", 4);
    
    // Try to read
    stream.clear();  // Clear state again
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    FileFooter copy;
    EXPECT_FALSE(copy.read(stream));
}

// Test: Read with corrupted end magic
TEST_F(FileFooterTest, ReadCorruptedEndMagic) {
    FileFooter original;
    original.addPacketEntry(100, 0);
    original.rowCount() = 1000;
    
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    // Find and corrupt the end magic
    size_t indexSize = original.encodedSize();
    stream.clear();  // Clear state
    stream.seekp(indexSize - sizeof(FileFooter::ConstSection));
    stream.write("XXXX", 4);
    
    // Try to read
    stream.clear();  // Clear state again
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    FileFooter copy;
    EXPECT_FALSE(copy.read(stream));
}

// Test: Read with corrupted checksum
TEST_F(FileFooterTest, ReadCorruptedChecksum) {
    FileFooter original;
    original.addPacketEntry(100, 0);
    original.rowCount() = 1000;
    
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    // Corrupt the checksum (last 8 bytes)
    stream.clear();  // Clear state
    stream.seekp(-8, std::ios::end);
    uint64_t badChecksum = 0xDEADBEEFDEADBEEFULL;
    stream.write(reinterpret_cast<const char*>(&badChecksum), 8);
    
    // Try to read
    stream.clear();  // Clear state again
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    FileFooter copy;
    EXPECT_FALSE(copy.read(stream));
}

// Test: Large index (many packets)
TEST_F(FileFooterTest, LargeIndex) {
    FileFooter original;
    
    // Add 1000 packets
    for (uint64_t i = 0; i < 1000; ++i) {
        original.addPacketEntry(i * 10000, i * 100);
    }
    original.rowCount() = 100000;
    
    // Write to stream
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    // Expected size: 4 (BIDX) + 1000*16 + 24 (ConstSection) = 16028 bytes
    EXPECT_EQ(original.encodedSize(), 16028);
    
    // Read back
    stream.clear();  // Clear state
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    FileFooter copy;
    EXPECT_TRUE(copy.read(stream));
    
    // Verify
    EXPECT_EQ(copy.packetIndex().size(), 1000);
    EXPECT_EQ(copy.rowCount(), 100000);
    
    // Spot check some entries
    EXPECT_EQ(copy.packetIndex()[0].byte_offset, 0);
    EXPECT_EQ(copy.packetIndex()[0].first_row, 0);
    
    EXPECT_EQ(copy.packetIndex()[500].byte_offset, 5000000);
    EXPECT_EQ(copy.packetIndex()[500].first_row, 50000);
    
    EXPECT_EQ(copy.packetIndex()[999].byte_offset, 9990000);
    EXPECT_EQ(copy.packetIndex()[999].first_row, 99900);
}

// Test: Get packets vector
TEST_F(FileFooterTest, GetPacketsVector) {
    FileFooter footer;
    
    footer.addPacketEntry(100, 0);
    footer.addPacketEntry(5000, 1000);
    footer.addPacketEntry(10000, 2000);
    
    const auto& packets = footer.packetIndex();
    EXPECT_EQ(packets.size(), 3);
    
    EXPECT_EQ(packets[0].byte_offset, 100);
    EXPECT_EQ(packets[0].first_row, 0);
    
    EXPECT_EQ(packets[1].byte_offset, 5000);
    EXPECT_EQ(packets[1].first_row, 1000);
    
    EXPECT_EQ(packets[2].byte_offset, 10000);
    EXPECT_EQ(packets[2].first_row, 2000);
}

// Test: Footer size constant
TEST_F(FileFooterTest, FooterSizeConstant) {
    EXPECT_EQ(sizeof(FileFooter::ConstSection), 24);
}

// Test: Edge case - maximum values
TEST_F(FileFooterTest, MaximumValues) {
    FileFooter original;
    
    // first_row must start at 0 and stay < row_count to satisfy the index
    // invariants; byte_offset and row_count still round-trip at UINT64_MAX.
    original.addPacketEntry(UINT64_MAX, 0);
    original.rowCount() = UINT64_MAX;
    
    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    
    stream.clear();  // Clear state
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
    FileFooter copy;
    EXPECT_TRUE(copy.read(stream));
    
    EXPECT_EQ(copy.packetIndex().size(), 1);
    EXPECT_EQ(copy.packetIndex()[0].byte_offset, UINT64_MAX);
    EXPECT_EQ(copy.packetIndex()[0].first_row, 0u);
    EXPECT_EQ(copy.rowCount(), UINT64_MAX);
}

// Test: NO_FILE_INDEX minimal footer (rows but empty index) is structurally
// valid and flagged as needing a rebuild.
TEST_F(FileFooterTest, EmptyIndexWithRowsNeedsRebuild) {
    FileFooter original;
    original.rowCount() = 1234;

    std::stringstream stream;
    EXPECT_TRUE(original.write(stream));
    stream.clear();
    stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);

    FileFooter copy;
    EXPECT_TRUE(copy.read(stream));
    EXPECT_EQ(copy.rowCount(), 1234u);
    EXPECT_TRUE(copy.packetIndex().empty());
    EXPECT_TRUE(copy.needsIndexRebuild());
    EXPECT_FALSE(copy.hasValidIndex());
}

// Test: structurally invalid packet indexes are rejected by read() even when
// the footer checksum is valid.
TEST_F(FileFooterTest, RejectsInvalidIndexInvariants) {
    struct BadCase {
        const char* name;
        PacketIndex index;
        uint64_t rows;
    };
    const std::vector<BadCase> cases = {
        {"first_row not zero", {{100, 5}}, 10},
        {"decreasing first_row", {{100, 0}, {200, 5}, {300, 4}}, 10},
        {"first_row beyond row_count", {{100, 0}, {200, 11}}, 10},
        {"decreasing byte_offset", {{200, 0}, {100, 5}}, 10},
        {"repeated byte_offset", {{100, 0}, {100, 5}}, 10},
        {"first_row beyond zero rows", {{100, 0}, {200, 1}}, 0},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        FileFooter original(c.index, c.rows);
        std::stringstream stream;
        ASSERT_TRUE(original.write(stream));
        stream.clear();
        stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
        FileFooter copy;
        EXPECT_FALSE(copy.read(stream)) << c.name;
    }
}

// Empty packets (a flush() with no row since the previous one) give several
// entries the same first_row. Files with them exist: they must stay readable.
TEST_F(FileFooterTest, AcceptsEmptyPacketsInIndex) {
    struct GoodCase {
        const char* name;
        PacketIndex index;
        uint64_t rows;
    };
    const std::vector<GoodCase> cases = {
        {"empty packet at the start", {{100, 0}, {200, 0}}, 10},
        {"empty packets in the middle", {{100, 0}, {200, 5}, {300, 5}, {400, 5}}, 10},
        {"empty packet at the end", {{100, 0}, {200, 10}}, 10},
        {"only empty packets", {{100, 0}, {200, 0}}, 0},
    };
    for (const auto& c : cases) {
        SCOPED_TRACE(c.name);
        FileFooter original(c.index, c.rows);
        std::stringstream stream;
        ASSERT_TRUE(original.write(stream));
        stream.clear();
        stream.seekg(-static_cast<int64_t>(sizeof(FileFooter::ConstSection)), std::ios::end);
        FileFooter copy;
        ASSERT_TRUE(copy.read(stream));
        ASSERT_EQ(copy.packetIndex().size(), c.index.size());
        // A row belongs to the last packet that starts at or before it.
        for (uint64_t row = 0; row < c.rows; ++row) {
            size_t want = 0;
            for (size_t p = 0; p < c.index.size(); ++p) {
                if (c.index[p].first_row <= row) want = p;
            }
            const auto it = copy.findPacket(row);
            ASSERT_NE(it, copy.packetIndex().end());
            EXPECT_EQ(static_cast<size_t>(it - copy.packetIndex().begin()), want) << "row " << row;
        }
        EXPECT_EQ(copy.findPacket(c.rows), copy.packetIndex().end());
    }
}
