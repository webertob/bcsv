/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/**
 * @file rebuild_child.cpp
 * @brief Child process for unclosed_file_test.cpp: opens a file with
 *        ReaderDirectAccess(path, rebuildFooter=true) and prints the row count.
 *
 * UnclosedFileTest.RebuildIndexesTheCompleteRows gives this program a time
 * limit and terminates it on timeout, so a rebuild that never ends fails the
 * test instead of hanging the suite or ending the gtest process before it
 * writes its XML report.
 *
 *     bcsv_rebuild_child <file>
 */

#include <bcsv/bcsv.h>

#include <cstdio>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: bcsv_rebuild_child <file>\n");
        return 2;
    }
    bcsv::ReaderDirectAccess<bcsv::Layout> reader;
    if (!reader.open(argv[1], true)) {
        std::fprintf(stderr, "%s\n", reader.getErrorMsg().c_str());
        return 1;
    }
    std::printf("%llu\n", static_cast<unsigned long long>(reader.rowCount()));
    return 0;
}
