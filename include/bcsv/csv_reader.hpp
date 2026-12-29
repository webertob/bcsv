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
 * @file csv_reader.hpp
 * @brief CsvReader template implementations.
 */

#include "csv_reader.h"
#include "csv_cell.h"
#include "row.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <streambuf>

namespace bcsv {

    // ── Constructor / Destructor ────────────────────────────────────────

    template<LayoutConcept LayoutType>
    CsvReader<LayoutType>::CsvReader(const LayoutType& layout, char delimiter, char decimalSep,
                                     bool collapseWhitespace)
        : row_(layout)
        , delimiter_(delimiter)
        , decimal_sep_(decimalSep)
        , collapse_whitespace_(collapseWhitespace)
    {
        line_buf_.reserve(4096);
        cells_.reserve(layout.columnCount());
    }

    template<LayoutConcept LayoutType>
    CsvReader<LayoutType>::~CsvReader() {
        if (isOpen()) {
            close();
        }
    }

    // ── Lifecycle ───────────────────────────────────────────────────────

    template<LayoutConcept LayoutType>
    void CsvReader<LayoutType>::close() {
        if (!stream_.is_open()) {
            return;
        }
        stream_.close();
        file_path_.clear();
        row_pos_ = 0;
        file_line_ = 0;
        parse_error_count_ = 0;
        resetChunk();
        row_.clear();
    }

    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::open(const FilePath& filepath, bool hasHeader) {
        err_msg_.clear();

        if (isOpen()) {
            err_msg_ = "Warning: File is already open: " + file_path_.string();
            if constexpr (DEBUG_OUTPUTS) {
                std::cerr << err_msg_ << std::endl;
            }
            return false;
        }

        try {
            FilePath absolutePath = std::filesystem::absolute(filepath);

            // Check if file exists
            if (!std::filesystem::exists(absolutePath)) {
                throw std::runtime_error("Error: File does not exist: " + absolutePath.string());
            }

            // Check if it's a regular file
            if (!std::filesystem::is_regular_file(absolutePath)) {
                throw std::runtime_error("Error: Path is not a regular file: " + absolutePath.string());
            }

            // Check read permissions
            std::error_code ec;
            auto perms = std::filesystem::status(absolutePath, ec).permissions();
            if (ec || (perms & std::filesystem::perms::owner_read) == std::filesystem::perms::none) {
                throw std::runtime_error("Error: No read permission for file: " + absolutePath.string());
            }

            // Open text file
            stream_.open(absolutePath, std::ios::in);
            if (!stream_.is_open()) {
                throw std::runtime_error("Error: Cannot open file for reading: " + absolutePath.string());
            }

            file_path_ = absolutePath;
            row_pos_ = 0;
            file_line_ = 0;
            parse_error_count_ = 0;
            resetChunk();
            row_.clear();

            // Read and validate header line
            if (hasHeader) {
                if (!readHeader()) {
                    throw std::runtime_error("Failed to read CSV header: " + err_msg_);
                }
            }

            return true;

        } catch (const std::exception& ex) {
            err_msg_ = ex.what();
            if (stream_.is_open()) {
                stream_.close();
            }
            file_path_.clear();
            return false;
        }
    }

    // ── Reading ─────────────────────────────────────────────────────────

    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::readNext() {
        if (!isOpen()) {
            return false;
        }

        // Iterative loop — avoids stack overflow on many empty or malformed lines
        while (true) {
            if (!fetchRecord()) {
                return false;  // clean EOF
            }

            // Split and parse
            splitLine(line_buf_);

            if (!parseCells()) {
                // Wrong number of cells — count and skip this line, try the next one
                // (iterative, no recursion)
                ++parse_error_count_;
                err_msg_ = "Warning: Failed to parse CSV line at file line " +
                           std::to_string(file_line_) + " (data row " + std::to_string(row_pos_) + ")";
                if constexpr (DEBUG_OUTPUTS) {
                    std::cerr << err_msg_ << std::endl;
                }
                continue;
            }

            row_pos_++;
            return true;
        }
    }

    /**
     * @brief Read the next logical record and split it into raw cells, without typed parsing.
     *
     * Same record assembly as readNext() (multi-line quoted fields, empty-line skip, LF/CRLF/CR
     * line ends, BOM strip at the start of the file) but the cells are left as raw string_views
     * (see rawCells()); the layout is not consulted for typing and row() is not updated.
     * Callers handle column-count mismatches and unquoting (see unquote()) themselves.
     *
     * @note One layout-derived behavior remains: splitLine() drops a single trailing empty
     *       cell when a record has exactly layout().columnCount()+1 fields (trailing-delimiter
     *       tolerance). Construct the reader with an EMPTY layout to get fully untouched
     *       tokenization in raw mode.
     */
    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::readNextRaw() {
        if (!isOpen() || !fetchRecord()) {
            return false;
        }
        splitLine(line_buf_);
        row_pos_++;
        return true;
    }

    // ── Private helpers ─────────────────────────────────────────────────

    /// Assemble one logical CSV record into line_buf_ (multi-line quoted fields,
    /// empty-line skip, UTF-8 BOM strip at the start of the file).
    /// A line ends at "\n", "\r\n" or a lone "\r" (classic Mac OS) — the same on every OS,
    /// whatever the stream's text-mode translation did. Outside quotes a line end ends the
    /// record and is dropped; inside a quoted field it is part of the value and kept as is.
    /// Returns false on clean EOF.
    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::fetchRecord() {
        while (true) {
            const bool atFileStart = (file_line_ == 0);
            line_buf_.clear();
            bool inQuotes = false;
            bool lineOpen = false;       // characters read since the last line end
            bool recordEnded = false;
            bool recordTooLarge = false;

            // One round per line, or per part of a line that spans two chunks.
            while (!recordEnded && (chunk_pos_ < chunk_.size() || fillChunk())) {
                const char* const begin = chunk_.data() + chunk_pos_;
                const char* const chunkEnd = chunk_.data() + chunk_.size();
                if (chunk_lf_ <= chunk_pos_) {
                    const void* lf = std::memchr(begin, '\n', static_cast<size_t>(chunkEnd - begin));
                    chunk_lf_ = lf ? static_cast<size_t>(static_cast<const char*>(lf) - chunk_.data())
                                   : chunk_.size();
                }
                const char* stop = chunk_.data() + chunk_lf_;    // next '\n', or chunkEnd
                bool lineEnd = stop != chunkEnd;

                // A '\r' directly before '\n' is the first half of a CRLF: kept for now
                // (stripped below when it ends the record). Any other '\r' ends the line.
                if (const void* cr = std::memchr(begin, '\r', static_cast<size_t>(stop - begin))) {
                    const char* const p = static_cast<const char*>(cr);
                    const bool beforeLf = p + 1 == stop &&
                        (lineEnd || stream_.rdbuf()->sgetc() == '\n');
                    if (!beforeLf) {
                        stop = p;
                        lineEnd = true;
                    }
                }

                const auto quotes = std::count(begin, stop, '"');
                inQuotes ^= (quotes & 1) != 0;

                size_t length = static_cast<size_t>(stop - begin);
                chunk_pos_ += length + (lineEnd ? 1 : 0);
                if (lineEnd) {
                    ++file_line_;
                    lineOpen = false;
                    recordEnded = !inQuotes;
                    length += inQuotes ? 1 : 0;   // a line end inside quotes is part of the value
                } else {
                    lineOpen = lineOpen || length != 0;
                }

                if (recordTooLarge) {
                    continue;                     // skip the rest of the record
                }
                if (length > MAX_ROW_LENGTH - line_buf_.size()) [[unlikely]] {
                    recordTooLarge = true;
                    line_buf_.clear();
                    line_buf_.shrink_to_fit();
                    err_msg_ = "Error: CSV record exceeds MAX_ROW_LENGTH (" +
                               std::to_string(MAX_ROW_LENGTH) + " bytes)";
                    continue;
                }
                line_buf_.append(begin, length);
            }
            if (lineOpen) {
                ++file_line_;   // last line without a line end
            }
            if (recordTooLarge) {
                return false;
            }
            if (!recordEnded && line_buf_.empty()) {
                return false;   // clean EOF (an unterminated quote hands back what it has)
            }

            if (atFileStart && line_buf_.starts_with("\xEF\xBB\xBF")) {
                line_buf_.erase(0, 3);   // UTF-8 BOM (Excel "CSV UTF-8")
            }
            if (!line_buf_.empty() && line_buf_.back() == '\r') {
                line_buf_.pop_back();    // the CR of the CRLF that ended the record
            }
            if (line_buf_.empty()) {
                continue;                // skip empty lines (iterative, no recursion)
            }
            return true;
        }
    }

    /// Read the next chunk of the file. Returns false at the end of the file.
    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::fillChunk() {
        chunk_.resize(CHUNK_SIZE);
        const std::streamsize got =
            stream_.rdbuf()->sgetn(chunk_.data(), static_cast<std::streamsize>(CHUNK_SIZE));
        chunk_.resize(got > 0 ? static_cast<size_t>(got) : 0);
        chunk_pos_ = 0;
        chunk_lf_ = 0;
        return !chunk_.empty();
    }

    /// Forget buffered input (open/close).
    template<LayoutConcept LayoutType>
    void CsvReader<LayoutType>::resetChunk() {
        chunk_.clear();
        chunk_pos_ = 0;
        chunk_lf_ = 0;
    }

    /// Record a typed-cell parse failure: count it, keep a message only for the first one
    /// (avoids a per-bad-cell string allocation on pathological input).
    template<LayoutConcept LayoutType>
    void CsvReader<LayoutType>::noteParseError(ColumnType type, size_t column) {
        ++parse_error_count_;
        if (parse_error_count_ == 1) {
            std::string type_name(toString(type));
            for (char& c : type_name) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            }
            err_msg_ = "Warning: Invalid " + type_name + " value at file line " +
                       std::to_string(file_line_) + ", column " + std::to_string(column);
        }
    }

    /// Read the CSV header record and validate column count against layout
    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::readHeader() {
        // Same record assembly as the data rows (line ends, BOM, quoted names).
        if (!fetchRecord()) {
            err_msg_ = "Error: CSV file is empty (no header line)";
            return false;
        }

        // Split header into column names
        splitLine(line_buf_);

        if (cells_.size() != layout().columnCount()) {
            err_msg_ = "Error: CSV header column count (" + std::to_string(cells_.size()) +
                       ") does not match layout column count (" + std::to_string(layout().columnCount()) + ")";
            return false;
        }

        // Optionally validate column names match (warning only, not a hard failure)
        for (size_t i = 0; i < cells_.size(); ++i) {
            std::string headerName = unquote(cells_[i]);
            std::string layoutName = std::string(layout().columnName(i));
            if (headerName != layoutName) {
                // Name mismatch is a warning, not an error
                // (user may have renamed columns or the CSV uses different naming)
                if constexpr (DEBUG_OUTPUTS) {
                    std::cerr << "Warning: CSV header column " << i << " name '"
                              << headerName << "' differs from layout name '"
                              << layoutName << "'" << std::endl;
                }
            }
        }

        return true;
    }

    /// Split a CSV line into cells, handling quoted fields
    template<LayoutConcept LayoutType>
    void CsvReader<LayoutType>::splitLine(const std::string& line) {
        cells_.clear();
        const char* data = line.data();
        size_t len = line.size();

        if (collapse_whitespace_) {
            // Whitespace-collapse mode: treat any run of spaces/tabs as a single
            // separator, skipping leading and trailing whitespace runs.
            size_t i = 0;
            while (i < len) {
                while (i < len && (data[i] == ' ' || data[i] == '\t')) ++i;
                if (i >= len) break;
                size_t start = i;
                bool inQuotes = false;
                while (i < len) {
                    char c = data[i];
                    if (c == '"') {
                        inQuotes = !inQuotes;
                    } else if (!inQuotes && (c == ' ' || c == '\t')) {
                        break;
                    }
                    ++i;
                }
                cells_.emplace_back(data + start, i - start);
            }
        } else {
            size_t start = 0;
            bool inQuotes = false;
            for (size_t i = 0; i <= len; ++i) {
                if (i == len || (!inQuotes && data[i] == delimiter_)) {
                    cells_.emplace_back(data + start, i - start);
                    start = i + 1;
                } else if (data[i] == '"') {
                    inQuotes = !inQuotes;
                }
            }
        }

        // Tolerate a single spurious trailing empty field produced by a trailing
        // delimiter (e.g. lines ending in a tab). Only drop it when it makes the
        // cell count match the layout, so legitimate trailing empty values are
        // preserved.
        if (cells_.size() == layout().columnCount() + 1 && cells_.back().empty()) {
            cells_.pop_back();
        }
    }

    /// Parse all cells into the row using the layout's type information
    template<LayoutConcept LayoutType>
    bool CsvReader<LayoutType>::parseCells() {
        const auto& lay = layout();

        if (cells_.size() != lay.columnCount()) {
            return false; // column count mismatch
        }

        for (size_t i = 0; i < cells_.size(); ++i) {
            const ColumnType type = lay.columnType(i);
            const CellStatus status = parseCellInto(type, cells_[i], decimal_sep_, row_, i, str_buf_);
            if (status >= CellStatus::OUT_OF_RANGE) [[unlikely]] {
                noteParseError(type, i);
            }
        }
        return true;
    }

    /// Unquote a CSV field: removes outer quotes and unescapes doubled quotes
    template<LayoutConcept LayoutType>
    std::string CsvReader<LayoutType>::unquote(std::string_view cell) {
        std::string result;
        detail::unquoteCell(cell, result);
        return result;
    }

} // namespace bcsv
