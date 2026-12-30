/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file write_reference_files.cpp
 * @brief Writes a fixed set of files and prints the xxHash64 of each. Every platform must print the same.
 *
 *     write_reference_files <directory> > hashes.txt
 *
 * Compare only builds with the same LZ4 version, for example with the bundled one
 * (-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON): the compressed bytes depend on it.
 */

#include <bcsv/bcsv.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace {

using namespace bcsv;

constexpr int ROWS = 2000, COLUMNS_PER_TYPE = 4;

Layout layoutWithAllTypes() {
    Layout layout;
    for (int i = 0; i < COLUMNS_PER_TYPE; ++i) {
        for (int type = 0; type <= static_cast<int>(ColumnType::STRING); ++type) {
            const auto t = static_cast<ColumnType>(type);
            layout.addColumn({std::string(toString(t)) + "_signal_" + std::to_string(i), t});
        }
    }
    return layout;
}

/// The strings of the counting column are all different; the other string columns repeat a few values, one of them "".
std::string textFor(int kind, int value) {
    if (kind != 1) value %= 5;
    return value == 0 ? "" : "text " + std::to_string(value);
}

/// Columns that are constant, count, change now and then, or change in every row; no functions of libm.
void fillRow(Row& row, int r) {
    for (size_t c = 0; c < row.layout().columnCount(); ++c) {
        const int kind = static_cast<int>(c) / (static_cast<int>(ColumnType::STRING) + 1);
        const int value = kind == 0 ? 7 : kind == 1 ? r : kind == 2 ? r / 100 : (r * 7919 + static_cast<int>(c)) % 1000 - 500;
        visitColumnType(row.layout().columnType(c), [&]<typename T>() {
            if constexpr (std::is_same_v<T, std::string>) row.set(c, textFor(kind, value));
            else if constexpr (std::is_same_v<T, bool>)   row.set(c, value % 2 != 0);
            else if constexpr (std::is_integral_v<T>)     row.set(c, static_cast<T>(value));
            else                                          row.set(c, static_cast<T>(value) * static_cast<T>(0.125));
        });
    }
}

template<typename WriterType>
void writeFile(const std::filesystem::path& file, size_t level, FileFlags flags) {
    Metadata header, footer;
    header.set("purpose", "reference file");
    header.setColumn(1, "unit", "m/s");
    footer.set("rows", uint64_t{ROWS});
    WriterType writer(layoutWithAllTypes());
    writer.setCreationTime(0);
    writer.setMetadata(header);
    if (!detail::hasFlag(flags, FileFlags::STREAM_MODE)) writer.setFooterMetadata(footer);
    if (!writer.open(file, true, level, 64, flags)) throw std::runtime_error(writer.getErrorMsg());
    for (int r = 0; r < ROWS; ++r) {
        fillRow(writer.row(), r);
        writer.writeRow();
    }
    writer.close();
}

template<typename WriterType>
void writeFiles(const std::filesystem::path& directory, const std::string& rowCodec) {
    const struct { const char* name; size_t level; FileFlags flags; } fileCodecs[] = {
        {"stream", 0, FileFlags::STREAM_MODE},
        {"stream_lz4", 1, FileFlags::STREAM_MODE},
        {"packet", 0, FileFlags::NONE},
        {"packet_lz4", 1, FileFlags::NONE},
        {"packet_lz4_batch", 6, FileFlags::BATCH_COMPRESS},
        {"packet_zstd_batch", 3, FileFlags::BATCH_COMPRESS | FileFlags::ZSTD_COMPRESS},
    };
    for (const auto& codec : fileCodecs) {
        const std::string name = rowCodec + "_" + codec.name + ".bcsv";
        writeFile<WriterType>(directory / name, codec.level, codec.flags);
        std::ifstream is(directory / name, std::ios::binary);
        const std::string bytes{std::istreambuf_iterator<char>(is), std::istreambuf_iterator<char>()};
        std::printf("%016llx  %s\n", static_cast<unsigned long long>(Checksum::compute(bytes.data(), bytes.size())), name.c_str());
    }
}

} // namespace

int main(int argc, char** argv) try {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <directory>\n", argv[0]);
        return 2;
    }
    writeFiles<WriterFlat<Layout>>(argv[1], "flat");
    writeFiles<WriterZoH<Layout>>(argv[1], "zoh");
    writeFiles<WriterDelta<Layout>>(argv[1], "delta");
    writeFiles<WriterDeltaSparse<Layout>>(argv[1], "delta_sparse");
    return 0;
} catch (const std::exception& ex) {
    std::fprintf(stderr, "%s\n", ex.what());
    return 1;
}
