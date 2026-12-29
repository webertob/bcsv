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
 * @file bench_temp_dir.hpp
 * @brief Directory for benchmark files, unique per process
 *
 * With a fixed path two benchmark processes (parallel lanes, or two library versions side by
 * side) overwrite each other's files and both report wrong numbers.
 */

#include <filesystem>
#include <iostream>
#include <random>
#include <string>

namespace bench {

/// Lives under std::filesystem::temp_directory_path() (honours TMPDIR), removed at exit.
class TempDir {
public:
    static TempDir& process() {
        static TempDir dir;
        return dir;
    }

    std::string file(const std::string& name) const { return (path_ / name).string(); }

    /// Leave the files in place and say where they are.
    void keep() { keep_ = true; }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

private:
    TempDir() {
        std::random_device random;
        do {
            path_ = std::filesystem::temp_directory_path() / ("bcsv_bench_" + std::to_string(random()));
        } while (!std::filesystem::create_directory(path_));  // false: name is taken
    }

    ~TempDir() {
        if (keep_) {
            std::cerr << "Benchmark files kept in " << path_.string() << "\n";
            return;
        }
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    std::filesystem::path path_;
    bool keep_ = false;
};

} // namespace bench
