/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file pipe_test.cpp
 * @brief Reader and Writer on streams that cannot seek (docs/adr/0019-pipes.md): a pipe gives what a file gives.
 */

#include <bcsv/bcsv.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "support/metadata_helpers.hpp"
#include "test_temp_utils.h"

using namespace bcsv;

namespace {

/// Hands out a text in pieces, as a pipe does, and cannot seek.
class Pipe : public std::streambuf {
public:
    Pipe(std::string bytes, size_t piece) : bytes_(std::move(bytes)), piece_(piece) {}
    size_t handedOut() const { return at_; }

protected:
    int_type underflow() override {
        const size_t size = std::min(piece_, bytes_.size() - at_);
        if (size == 0) return traits_type::eof();
        setg(bytes_.data() + at_, bytes_.data() + at_, bytes_.data() + at_ + size);
        at_ += size;
        return traits_type::to_int_type(*gptr());
    }

private:
    std::string bytes_;
    size_t piece_, at_ = 0;
};

/// What reading gives.
struct Outcome {
    bool opened = false, failed = false, footer = false;
    uint64_t rows = 0;
    std::string content, metadata;
    bool operator==(const Outcome&) const = default;
};

std::ostream& operator<<(std::ostream& os, const Outcome& o) {
    return os << "opened " << o.opened << ", failed " << o.failed << ", footer " << o.footer << ", rows " << o.rows;
}

Outcome readAll(Reader<Layout>& reader, bool opened) {
    Outcome result;
    result.opened = opened;
    if (!opened) return result;
    RowCodecFlat001<Layout> codec;
    codec.setup(reader.layout());
    ByteBuffer buffer;
    try {
        while (reader.readNext()) {
            buffer.clear();
            const auto bytes = codec.serialize(reader.row(), buffer);
            result.content.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            ++result.rows;
        }
        EXPECT_FALSE(reader.readNext());   // the end stays the end
        result.footer = reader.hasFooter();
        result.metadata = bcsv_test::textOf(reader.headerMetadata()) + "|" + bcsv_test::textOf(reader.footerMetadata());
    } catch (const std::exception&) {
        result.failed = true;
    }
    return result;
}

Outcome fromPipe(const std::string& bytes, size_t piece = 1000) {
    Pipe pipe(bytes, piece);
    std::istream stream(&pipe);
    Reader<Layout> reader;
    const bool opened = reader.open(stream);
    return readAll(reader, opened);
}

std::string bytesOf(const std::filesystem::path& file) {
    std::ifstream is(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(is), {}};
}

struct Codec {
    const char* row;
    const char* file;
};
std::ostream& operator<<(std::ostream& os, const Codec& c) { return os << c.row << "_" << c.file; }

class PipeTest : public ::testing::TestWithParam<Codec> {
protected:
    static constexpr uint64_t CREATED = 1700000000;

    Outcome fromFile(const std::string& bytes) {
        std::ofstream(path_, std::ios::binary) << bytes;
        Reader<Layout> reader;
        const bool opened = reader.open(path_);
        return readAll(reader, opened);
    }

    /// Writes `rows` rows with open(writer), in packets of 20 rows.
    template<typename Open>
    void write(size_t rows, size_t textSize, Open&& open) {
        const Layout layout({{"t", ColumnType::INT64}, {"on", ColumnType::BOOL}, {"v", ColumnType::DOUBLE}, {"s", ColumnType::STRING}});
        visitWriter(layout, rowCodecId(GetParam().row), [&](auto& writer) {
            const FileCodecId file = fileCodecId(GetParam().file);
            writer.setCreationTime(CREATED);
            Metadata header;
            header.set("operator", std::string("me"));
            writer.setMetadata(header);
            if (!isStream(file)) {
                Metadata footer;
                footer.set("finished", true);
                writer.setFooterMetadata(footer);
            }
            ASSERT_TRUE(open(writer, isCompressed(file) ? size_t{1} : size_t{0}, fileCodecFlags(file))) << writer.getErrorMsg();
            for (size_t i = 0; i < rows; ++i) {
                writer.row().set(0, static_cast<int64_t>(i / 2));   // every second row is a repeat for zoh
                writer.row().set(1, i % 8 < 4);
                writer.row().set(2, static_cast<double>(i / 2) * 0.1);
                writer.row().set(3, std::string(textSize, static_cast<char>('a' + i / 2 % 20)));
                writer.writeRow();
                if (i % 20 == 19) writer.flush();
            }
            writer.close();
        });
    }

    std::string written(size_t rows, size_t textSize = 5, size_t packetKB = 64) {
        std::ostringstream sink;
        write(rows, textSize, [&](auto& writer, size_t level, FileFlags flags) { return writer.open(sink, level, packetKB, flags); });
        return sink.str();
    }

    bcsv_test::ScopedTempDir dir_{"pipe"};
    std::filesystem::path path_ = dir_.path() / "data.bcsv";
};

TEST_P(PipeTest, WriterGivesTheBytesOfAFile) {
    write(100, 5, [&](auto& writer, size_t level, FileFlags flags) { return writer.open(path_, true, level, 64, flags); });
    const std::string file = bytesOf(path_);
    EXPECT_EQ(written(100), file);

    // The index counts from the start of the data, wherever in the sink that is.
    std::ostringstream sink;
    sink << "something before";
    write(100, 5, [&](auto& writer, size_t level, FileFlags flags) { return writer.open(sink, level, 64, flags); });
    EXPECT_EQ(sink.str(), "something before" + file);
}

TEST_P(PipeTest, ReaderGivesTheContentOfTheFile) {
    const std::string bytes = written(100);
    const Outcome file = fromFile(bytes);
    EXPECT_EQ(file.rows, 100u);
    EXPECT_NE(file.metadata, "|");
    for (const size_t piece : {size_t{1}, size_t{7}, size_t{65536}}) EXPECT_EQ(fromPipe(bytes, piece), file) << piece;
}

TEST_P(PipeTest, EveryInterruptionIsJudgedLikeInAFile) {
    const std::string bytes = written(45);
    for (size_t size = 0; size < bytes.size(); ++size) {
        const std::string cut = bytes.substr(0, size);
        ASSERT_EQ(fromPipe(cut), fromFile(cut)) << "cut at " << size << " of " << bytes.size();
        if (size % 7 != 0) continue;
        const std::string zeros = cut + std::string(50, '\0');
        ASSERT_EQ(fromPipe(zeros), fromFile(zeros)) << "zeros from " << size;
    }
}

TEST_P(PipeTest, EveryDamageIsJudgedLikeInAFile) {
    const std::string bytes = written(45);
    for (size_t at = 0; at < bytes.size(); ++at) {
        std::string damaged = bytes;
        damaged[at] = static_cast<char>(damaged[at] ^ (1 << at % 8));
        ASSERT_EQ(fromPipe(damaged), fromFile(damaged)) << "bit " << at % 8 << " of byte " << at;
    }
    ASSERT_EQ(fromPipe(bytes + bytes), fromFile(bytes + bytes)) << "another file behind";
    ASSERT_EQ(fromPipe(bytes + "junk"), fromFile(bytes + "junk"));
}

TEST_P(PipeTest, RowsAndPacketsLargerThanTheBuffer) {
    const std::string bytes = written(60, 65535, 1200);   // the longest text: a row does not fit the buffer of 64 KB
    EXPECT_EQ(fromPipe(bytes), fromFile(bytes));
    const std::string cut = bytes.substr(0, bytes.size() * 2 / 3);
    EXPECT_EQ(fromPipe(cut), fromFile(cut));
}

constexpr Codec CODECS[] = {
#ifdef BCSV_HAS_BATCH_CODEC
    {"delta", "packet_lz4_batch"}, {"zoh", "packet_lz4_batch"}, {"delta_sparse", "packet_lz4_batch"},
#endif
#ifdef BCSV_HAS_ZSTD
    {"delta", "packet_zstd_batch"},
#endif
    {"flat", "packet"}, {"zoh", "packet"}, {"delta", "packet_lz4"}, {"delta_sparse", "packet_lz4"},
    {"flat", "stream"}, {"zoh", "stream"}, {"delta", "stream_lz4"}, {"zoh", "stream_lz4"},
};
INSTANTIATE_TEST_SUITE_P(Codecs, PipeTest, ::testing::ValuesIn(CODECS), ::testing::PrintToStringParamName());

TEST(Pipe, FilesOfReleasedVersions) {
    size_t files = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(BCSV_GOLDEN_DATA_DIR)) {
        if (entry.path().extension() != ".bcsv") continue;
        Reader<Layout> reader;
        const bool opened = reader.open(entry.path());
        EXPECT_EQ(fromPipe(bytesOf(entry.path())), readAll(reader, opened)) << entry.path();
        ++files;
    }
    EXPECT_GT(files, 10u);
}

TEST(Pipe, RowsComeAsSoonAsTheyAreThere) {
    std::ostringstream sink;
    const Layout layout({{"t", ColumnType::INT64}});
    WriterFlat<Layout> writer(layout);
    ASSERT_TRUE(writer.open(sink, 0, 64, FileFlags::NONE));
    for (int64_t i = 0; i < 1000; ++i) {
        writer.row().set(0, i);
        writer.writeRow();
    }
    writer.close();
    Pipe pipe(sink.str(), 100);
    std::istream stream(&pipe);
    Reader<Layout> reader;
    ASSERT_TRUE(reader.open(stream));
    EXPECT_FALSE(reader.hasFooter());                // not known yet
    for (int i = 0; i < 20; ++i) ASSERT_TRUE(reader.readNext());
    EXPECT_LE(pipe.handedOut(), 400u);               // header and 20 rows of 9 bytes, not the 9 KB of the file
}

TEST(Pipe, StreamsThatFail) {
    std::istringstream empty;
    Reader<Layout> reader;
    EXPECT_FALSE(reader.open(empty));
    EXPECT_FALSE(reader.getErrorMsg().empty());
    empty.setstate(std::ios::failbit);
    EXPECT_FALSE(reader.open(empty));
    EXPECT_FALSE(reader.isOpen());

    /// Takes `room` bytes, then no more: a full disk, or a program that stopped reading.
    struct Full : std::streambuf {
        std::streamsize room;
        explicit Full(std::streamsize bytes) : room(bytes) {}
        std::streamsize xsputn(const char*, std::streamsize n) override {
            const auto taken = std::min(n, room);
            room -= taken;
            return taken;
        }
    };
    for (const std::streamsize room : {10, 100}) {
        Full full(room);
        std::ostream sink(&full);
        WriterFlat<Layout> writer(Layout({{"t", ColumnType::INT64}}));
        const bool opened = writer.open(sink, 0, 64, FileFlags::NONE);
        EXPECT_EQ(opened, room == 100);
        if (!opened) continue;
        const auto fill = [&writer] {
            for (int64_t i = 0; i < 100; ++i) {
                writer.row().set(0, i);
                writer.writeRow();
            }
            writer.close();
        };
        EXPECT_THROW(fill(), std::runtime_error);
        EXPECT_FALSE(writer.isOpen());
    }
}

}  // namespace
