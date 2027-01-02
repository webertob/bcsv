/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/**
 * @file file_patch.h
 * @brief Patch files: bcsvCompare --diff --format patch writes them, bcsvPatch applies them.
 *
 * A patch is a BCSV file (docs/PATCH_FORMAT.md), so every tool can show it. Its rows are those of a unified diff:
 * the columns patch.op (" ", "-" or "+") and patch.row, then the columns of the data.
 */

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <bcsv/bcsv.h>
#include "change_set.h"
#include "cli_edit.h"
#include "cli_io.h"

namespace bcsv_cli {

inline constexpr size_t PATCH_COLUMNS = 2;   ///< patch.op and patch.row, before those of the data
inline constexpr uint64_t PATCH_VERSION = 1;

/// Writes the differences between two files with the same columns as a patch.
class PatchWriter {
public:
    explicit PatchWriter(const bcsv::Layout& data) : writer_(patchLayout(data)) {}

    void open(const std::string& path, const FileChanges& files) {
        bcsv::Metadata manifest;
        manifest.set("patch.version", PATCH_VERSION);
        manifest.set("patch.base_rows", files.rows_base);
        manifest.set("patch.new_rows", files.rows_changed);
        if (files.creation_time) {
            manifest.set("patch.-creation_time", files.creation_time->first);
            manifest.set("patch.+creation_time", files.creation_time->second);
        }
        for (const auto& [section, changes] : {std::pair("header.", &files.header), std::pair("footer.", &files.footer)}) {
            for (const MetadataChange& change : *changes) {
                if (change.from) manifest.set(std::string("patch.-") + section + change.key, *change.from);
                if (change.to) manifest.set(std::string("patch.+") + section + change.key, *change.to);
            }
        }
        writer_.setMetadata(std::move(manifest));
        writer_.setCreationTime(0);   // the same differences give the same bytes
        openOutput(writer_, path, true, bcsv::DEFAULT_COMPRESSION_LEVEL, bcsv::DEFAULT_PACKET_SIZE_KB, resolveCodecFlags(DEFAULT_FILE_CODEC, 1).flags);
    }
    void hunk(const Hunk& hunk, RowPacker& packer) {
        for (const HunkRow& row : hunk.rows) {
            const bcsv::Row& data = packer.unpack(row.bytes);
            writer_.row().set(0, std::string(1, row.op));
            writer_.row().set(1, row.row);
            for (size_t i = 0; i < data.layout().columnCount(); ++i) {
                if (data.layout().columnType(i) == bcsv::ColumnType::VOID) continue;
                data.visitConst(i, [&](size_t, const auto& value) { writer_.row().set(PATCH_COLUMNS + i, value); });
            }
            writer_.writeRow();
        }
    }
    void close() { writer_.close(); }

private:
    static bcsv::Layout patchLayout(const bcsv::Layout& data) {
        bcsv::Layout layout;
        layout.addColumn({"patch.op", bcsv::ColumnType::STRING});
        layout.addColumn({"patch.row", bcsv::ColumnType::UINT64});
        for (size_t i = 0; i < data.columnCount(); ++i) {
            layout.addColumn({data.columnName(i), data.columnType(i)});
            if (layout.columnName(PATCH_COLUMNS + i) != data.columnName(i))
                throw std::runtime_error("A file with a column \"" + std::string(data.columnName(i)) + "\" cannot have a patch: patches use that name");
        }
        return layout;
    }

    bcsv::WriterDelta<bcsv::Layout> writer_;
};

/// A patch that is read, forwards or backwards.
class PatchReader {
public:
    PatchReader(const std::string& path, bool reverse) : reverse_(reverse), source_(path) {
        const auto& reader = source_.reader();
        const bcsv::Layout& layout = reader.layout();
        const auto* version = reader.headerMetadata().find("patch.version");
        if (!version || layout.columnCount() < PATCH_COLUMNS || layout.columnType(0) != bcsv::ColumnType::STRING || layout.columnType(1) != bcsv::ColumnType::UINT64)
            throw std::runtime_error(path + " is not a patch (bcsvCompare --diff --format patch makes one)");
        if (!sameValue(*version, PATCH_VERSION)) throw std::runtime_error(path + " is a patch of another version: " + metadataValue(*version));
        if (!reader.hasFooter()) throw std::runtime_error(path + " is incomplete");

        std::map<std::string, MetadataChange> header, footer;
        uint64_t rows[2] = {}, created[2] = {};
        for (const auto& [key, value] : reader.headerMetadata()) {
            const auto number = [&value = value] { return std::holds_alternative<uint64_t>(value) ? std::get<uint64_t>(value) : 0; };
            if (key == "patch.base_rows") rows[reverse] = number();
            if (key == "patch.new_rows") rows[!reverse] = number();
            if (key.size() < 8 || (key[6] != '-' && key[6] != '+')) continue;
            const bool to = (key[6] == '+') != reverse;
            const std::string rest = key.substr(7);
            if (rest == "creation_time") {
                created[to] = number();
                files_.creation_time = {created[0], created[1]};
            }
            for (const auto& [section, changes] : {std::pair(std::string("header."), &header), std::pair(std::string("footer."), &footer)}) {
                if (!rest.starts_with(section)) continue;
                const std::string name = rest.substr(section.size());
                MetadataChange& change = (*changes)[name];
                change.key = name;
                (to ? change.to : change.from) = value;
            }
        }
        for (auto& entry : header) files_.header.push_back(std::move(entry.second));
        for (auto& entry : footer) files_.footer.push_back(std::move(entry.second));
        files_.rows_base = rows[0];
        files_.rows_changed = rows[1];
        std::vector<size_t> columns;
        for (size_t i = PATCH_COLUMNS; i < layout.columnCount(); ++i) columns.push_back(i);
        data_ = std::make_unique<RowPacker>(layout, columns);
    }

    FileChanges& files() { return files_; }
    RowPacker& packer() { return *data_; }
    uint64_t rowCount() const { return source_.reader().rowCount(); }

    /// The next row of the patch.
    bool next(HunkRow& row) {
        if (!source_.advance()) return false;
        const bcsv::Row& stored = source_.reader().row();
        const std::string& op = stored.get<std::string>(0);
        if (op != " " && op != "-" && op != "+") throw std::runtime_error("The patch has a row with the operation " + jsonStr(op));
        row.op = op[0];
        row.row = stored.get<uint64_t>(1);
        if (reverse_ && row.op == ' ') row.row += shift_;   // the number in the other file
        shift_ += row.op == '+';
        shift_ -= row.op == '-';
        if (reverse_ && row.op != ' ') row.op = row.op == '-' ? '+' : '-';
        data_->pack(stored, row.bytes);
        return true;
    }

private:
    bool        reverse_;
    uint64_t    shift_ = 0;    ///< rows added minus rows removed so far; can wrap around
    RowSource   source_;
    FileChanges files_;
    std::unique_ptr<RowPacker> data_;
};

/// The file is not the one that the patch was made for: exit code 1.
struct Refused : std::runtime_error {
    using std::runtime_error::runtime_error;
};

/// The metadata of the patched file.
inline bcsv::Metadata patched(bcsv::Metadata metadata, const std::vector<MetadataChange>& changes, const char* section) {
    for (const MetadataChange& change : changes) {
        const auto* value = metadata.find(change.key);
        const auto text = [](const bcsv::MetadataValue* v) { return v ? metadataValue(*v) : std::string("missing"); };
        if ((value != nullptr) != change.from.has_value() || (value && !sameValue(*value, *change.from)))
            throw Refused(std::string("The ") + section + " metadata " + jsonStr(change.key) + " is " + text(value) + ", but the patch expects " +
                          text(change.from ? &*change.from : nullptr));
    }
    for (const MetadataChange& change : changes) {
        metadata.erase(change.key);
        if (change.to) metadata.set(change.key, *change.to);
    }
    return metadata;
}

/// Passes the rows of the patched file to write(row), and checks every row that the patch knows.
/// @return the numbers of rows removed and added
template<typename Write>
std::pair<uint64_t, uint64_t> applyRows(PatchReader& patch, RowSource& base, Write&& write) {
    uint64_t written = 0, removed = 0, added = 0;
    RowBytes row;
    const auto copyUntil = [&](const uint64_t& position, uint64_t end) {
        while (position < end) {
            if (!base.next(row)) throw Refused("The file ends at row " + std::to_string(base.position()) + ", before the place of a change");
            write(row);
            ++written;
        }
    };
    for (HunkRow change; patch.next(change);) {
        if (change.op == '+') {
            copyUntil(written, change.row);
            write(change.bytes);
            ++written;
            ++added;
            continue;
        }
        while (base.position() < change.row) copyUntil(written, written + 1);
        if (!base.next(row) || !(row == change.bytes))
            throw Refused("Row " + std::to_string(change.row) + " is not as the patch expects:\n  file:  " +
                          cellsAsText(patch.packer().unpack(row), selectedColumns("", patch.packer().layout())) + "\n  patch: " +
                          cellsAsText(patch.packer().unpack(change.bytes), selectedColumns("", patch.packer().layout())));
        if (change.op == '-') {
            ++removed;
        } else {
            write(row);
            ++written;
        }
    }
    while (base.next(row)) {
        write(row);
        ++written;
    }
    if (written != patch.files().rows_changed) throw Refused("The result has " + std::to_string(written) + " rows, but the patch expects " + std::to_string(patch.files().rows_changed));
    return {removed, added};
}

/// Writes `in` with the changes of the patch to `out`, which can be the same path. Throws Refused if the patch does not fit.
/// @return the numbers of rows removed and added
inline std::pair<uint64_t, uint64_t> applyPatch(PatchReader& patch, const std::string& in, const std::string& out, bool dry_run) {
    namespace fs = std::filesystem;
    const FileChanges& files = patch.files();
    bcsv::Metadata header, footer;
    {
        const bcsv::detail::StoredFile file(in);
        if (!(file.layout == patch.packer().layout())) throw Refused("The columns of the file are not those of the patch");
        header = patched(file.header.metadata(), files.header, "header");
        footer = patched(file.footer.metadata(), files.footer, "footer");
        if (file.has_footer && file.footer.rowCount() != files.rows_base)
            throw Refused("The file has " + std::to_string(file.footer.rowCount()) + " rows, the patch is for one with " + std::to_string(files.rows_base));
    }
    const std::optional<uint64_t> creation_time = files.creation_time ? std::optional(files.creation_time->second) : std::nullopt;
    if (patch.rowCount() == 0) {
        if (!dry_run) replaceMetadata(in, out, header, footer, false, creation_time);
        return {0, 0};
    }
    auto base = std::make_unique<RowSource>(in);
    if (dry_run) return applyRows(patch, *base, [](const RowBytes&) {});
    std::pair<uint64_t, uint64_t> counts;
    const auto& reader = base->reader();
    const Encoding encoding(reader.fileHeader());
    const auto codec = resolveCodecFlags(encoding.file_codec, encoding.compression_level);
    writeViaTemp(in == out ? fs::canonical(in) : fs::path(out), [&](const fs::path& path) {
        bcsv::visitWriter(reader.layout(), bcsv::rowCodecId(encoding.row_codec), [&](auto& writer) {
            writer.setMetadata(header);
            writer.setFooterMetadata(footer);
            writer.setCreationTime(creation_time.value_or(reader.fileHeader().getCreationTime()));
            openOutput(writer, path.string(), true, codec.comp_level, encoding.block_size_kb, codec.flags);
            counts = applyRows(patch, *base, [&](const RowBytes& row) { writer.write(base->packer().unpack(row)); });
            writer.close();
        });
        base.reset();   // Windows does not replace an open file
    });
    return counts;
}

} // namespace bcsv_cli
