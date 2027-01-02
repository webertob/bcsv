/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

#pragma once

/** @file cli_files.h  Tools for many files, bcsvGrep and bcsvSed: which files, and which of them by their metadata. */

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler_vm.h>   // globMatches()
#include "cli_app.h"
#include "cli_io.h"

namespace bcsv_cli {

/// The files on the command line, in --files-from and in directories.
struct FileArguments {
    std::vector<std::string> paths;
    bool        recursive = false;
    bool        null = false;
    std::string glob = "*.bcsv";
    std::string files_from;

    void addOptions(CLI::App& app) {
        app.add_option("FILES", paths, "BCSV files; \"-\", or none: standard input");
        app.add_flag("-r,--recursive", recursive, "Take the files in directories and below (default: the current one)");
        app.add_option("--glob,--include", glob, "With -r: names of the files to take, with * and ?")->capture_default_str();
        app.add_option("--files-from", files_from, "Read more file names from FILE, one per line; \"-\": standard input")->type_name("FILE");
        app.add_flag("--null", null, "File names in lists, read or written, end with NUL (for xargs -0, find -print0)");
    }

    /// All files. Those of each directory or pattern are sorted, so that the result does not depend on the file system.
    /// Directories that cannot be read are reported, and counted in `unreadable`.
    std::vector<std::string> collect(size_t& unreadable) const {
        std::vector<std::string> given = paths;
        if (!files_from.empty()) readList(given);
        if (given.empty() && files_from.empty()) given.push_back(recursive ? "." : "-");
        if (given == std::vector<std::string>{"-"} && isTerminal(STDIN_FD)) {
            throw std::invalid_argument("no input: give FILES, use -r or a pipe");
        }
        std::vector<std::string> files;
        for (const std::string& path : given) {
            const size_t first = files.size();
            if (isPattern(path)) {
                addMatches(path, files);
            } else if (std::error_code ignored; path == "-" || !std::filesystem::is_directory(path, ignored)) {
                files.push_back(path);
            } else if (recursive) {
                addDirectory(path, files, unreadable);
            } else {
                throw std::invalid_argument(path + " is a directory; use -r for the files in it");
            }
            std::sort(files.begin() + static_cast<std::ptrdiff_t>(first), files.end());
        }
        return files;
    }

private:
    /// cmd and PowerShell leave *.bcsv to the program. On other systems the shell has done it, and a file can have such a name.
    static bool isPattern([[maybe_unused]] const std::string& path) {
#ifdef _WIN32
        return path.find_first_of("*?") != std::string::npos;
#else
        return false;
#endif
    }

    static void addMatches(const std::filesystem::path& pattern, std::vector<std::string>& files) {
        const size_t first = files.size();
        const auto directory = pattern.parent_path();
        for (const auto& entry : std::filesystem::directory_iterator(directory.empty() ? "." : directory)) {
            const auto name = entry.path().filename();
            if (bcsv::detail::globMatches(pattern.filename().string(), name.string())) files.push_back((directory / name).generic_string());
        }
        if (files.size() == first) throw std::invalid_argument("no file matches " + pattern.string());
    }

    void readList(std::vector<std::string>& names) const {
        std::ifstream file;
        if (files_from != "-") {
            file.open(files_from, std::ios::binary);
            if (!file) throw std::invalid_argument("--files-from: cannot open " + files_from);
        }
        std::istream& list = files_from == "-" ? std::cin : file;
        for (std::string name; std::getline(list, name, null ? '\0' : '\n');) {
            if (!null && name.ends_with('\r')) name.pop_back();   // a list that was made on Windows
            if (!name.empty()) names.push_back(name);
        }
    }

    void addDirectory(const std::filesystem::path& directory, std::vector<std::string>& files, size_t& unreadable) const {
        namespace fs = std::filesystem;
        std::error_code error, ignored;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
            const std::string name = it->path().filename().string();
            if (name.starts_with('.') || it->is_symlink(ignored)) continue;   // such as .git; a link would lead to a file twice
            if (it->is_directory(ignored)) addDirectory(it->path(), files, unreadable);
            else if (it->is_regular_file(ignored) && bcsv::detail::globMatches(glob, name)) files.push_back(it->path().generic_string());
        }
        if (error) {
            std::cerr << "Error: cannot read " << directory.string() << ": " << error.message() << "\n";
            ++unreadable;
        }
    }
};

/// The text that patterns for a metadata value are compared with: as bcsvHeader -m prints it, but without quotes.
inline std::string metadataText(const bcsv::MetadataValue& value) {
    if (const auto* text = std::get_if<std::string>(&value)) return *text;
    if (const auto* json = std::get_if<bcsv::Json>(&value)) return json->text;
    const std::string text = metadataValue(value);
    return text.starts_with('"') ? text.substr(1, text.size() - 2) : text;
}

inline char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

/// Whether all of `text` matches a pattern with * and ?.
inline bool textMatches(std::string pattern, std::string text, bool ignore_case) {
    if (ignore_case)
        for (std::string* s : {&pattern, &text}) std::transform(s->begin(), s->end(), s->begin(), lower);
    return bcsv::detail::globMatches(pattern, text);
}

/// Whether the text of a value matches a pattern, or both are the same number, such as 2.1 and 2.10.
inline bool metadataMatches(const bcsv::MetadataValue& value, const std::string& pattern, bool ignore_case) {
    if (textMatches(pattern, metadataText(value), ignore_case)) return true;
    double wanted = 0;
    const char* const end = pattern.data() + pattern.size();
    const auto [last, error] = bcsv::compat::from_chars(pattern.data(), end, wanted);
    if (error != std::errc{} || last != end) return false;
    return std::visit([wanted](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (!std::is_arithmetic_v<T> || std::is_same_v<T, bool>) return false;
        else if constexpr (std::is_same_v<T, double>) return v == wanted;
        else return static_cast<double>(v) == wanted && std::abs(wanted) < 9007199254740992.0;   // 2^53: a double is exact up to there
    }, value);
}

/// A condition of --where-meta: [header:|footer:]KEY[=VALUE], where KEY and VALUE can have * and ?.
class MetadataCondition {
public:
    explicit MetadataCondition(const std::string& text, bool ignore_case = false) : key_(text), ignore_case_(ignore_case) {
        if (key_.starts_with("header:"))      in_footer_ = false;
        else if (key_.starts_with("footer:")) in_header_ = false;
        if (!in_header_ || !in_footer_) key_.erase(0, 7);
        const size_t eq = key_.find('=');
        has_value_ = eq != std::string::npos;
        if (has_value_) {
            value_ = key_.substr(eq + 1);
            key_.erase(eq);
        }
        if (key_.empty()) throw std::invalid_argument("--where-meta: expected [header:|footer:]KEY[=VALUE], got '" + text + "'");
    }

    bool holds(const bcsv::Metadata& header, const bcsv::Metadata& footer) const {
        const auto found = [this](const bcsv::Metadata& metadata) {
            return std::any_of(metadata.begin(), metadata.end(), [this](const auto& entry) {
                return textMatches(key_, entry.first, ignore_case_) && (!has_value_ || metadataMatches(entry.second, value_, ignore_case_));
            });
        };
        return (in_header_ && found(header)) || (in_footer_ && found(footer));
    }

    static void addOption(CLI::App& app, std::vector<std::string>& conditions) {
        app.add_option("--where-meta", conditions,
                       "Only files with this metadata, [header:|footer:]KEY[=VALUE], where * and ? are wildcards (repeatable: all must hold)")
            ->type_name("KEY[=VALUE]")->allow_extra_args(false);
    }

    /// Whether all conditions hold for a file, of which only header and footer are read.
    static bool allHold(const std::vector<MetadataCondition>& conditions, const bcsv::detail::StoredFile& file) {
        return std::all_of(conditions.begin(), conditions.end(), [&file](const MetadataCondition& condition) {
            return condition.holds(file.header.metadata(), file.footer.metadata());
        });
    }

private:
    std::string key_, value_;
    bool        has_value_ = false, in_header_ = true, in_footer_ = true, ignore_case_;
};

} // namespace bcsv_cli
