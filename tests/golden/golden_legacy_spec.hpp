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
 * @file golden_legacy_spec.hpp
 * @brief Golden files of releases older than 1.5.0, and of 1.5.0 built without
 *        git: which directory holds which cases, and the version in the header.
 *
 * Shared by generate_golden_legacy.cpp and golden_legacy_test.cpp. Cases, schemas
 * and the value formula come from golden_spec.hpp. Change a list here and
 * regenerate the directory with generate_golden_legacy.sh.
 *
 * A directory is data/<release>/, or data/<release>_nogit/ for a build without
 * git, which stamps a fallback version.
 *
 * 1.0 and 1.1 are refused by design; a few tiny files each pin the refusal.
 * From 1.2.0 on the files must be read.
 */

#include "golden_spec.hpp"

#include <algorithm>
#include <stdexcept>

namespace golden {

struct Release {
    std::string              dir;             ///< data/<dir>/
    std::string              header_version;  ///< version bytes of every file in it
    std::vector<std::string> cases;
    std::vector<std::string> multi_packet;    ///< of those: the file holds more than one packet
};

/// The cases of golden_spec.hpp plus the ones only these releases need.
inline const std::vector<Case>& legacyCases() {
    static const std::vector<Case> all = [] {
        std::vector<Case> out = cases();
        auto add = [&out](const std::string& name, Schema s, RowCodec r, FileCodec f) -> Case& {
            Case c;
            c.name = name;
            c.schema = s;
            c.row_codec = r;
            c.file_codec = f;
            out.push_back(c);
            return out.back();
        };
        using R = RowCodec;
        using F = FileCodec;
        using S = Schema;

        // refused releases: a few rows, two packets
        auto addShort = [&add](const std::string& name, Schema s, RowCodec r, FileCodec f) {
            Case& c = add(name, s, r, f);
            c.rows = 4;
            c.flush_every = 2;
        };
        addShort("tiny_flat_packetlz4", S::All, R::Flat, F::PacketLz4);
        addShort("tiny_zoh_packet", S::All, R::ZoH, F::Packet);

        // A 1.0 header is 12 bytes with 16-bit column types, so the byte a later
        // reader takes for the major version is the first column's type: UINT8 is
        // 1. With these types the whole header then parses as a later one.
        addShort("uint8first_flat_packetlz4", S::Uint8First, R::Flat, F::PacketLz4);

        // 1.2.0 has neither the batch codec nor the delta row codec
        add("level9_zoh_packetlz4", S::All, R::ZoH, F::PacketLz4).level = 9;
        add("level9_flat_streamlz4", S::All, R::Flat, F::StreamLz4).level = 9;
        add("noindex_zoh_packetlz4", S::All, R::ZoH, F::PacketLz4).no_index = true;
        add("norows_flat_packet", S::All, R::Flat, F::Packet).rows = 0;
        add("norows_zoh_packetlz4", S::All, R::ZoH, F::PacketLz4).rows = 0;
        add("norows_zoh_streamlz4", S::All, R::ZoH, F::StreamLz4).rows = 0;
        add("string1_zoh_stream", S::String1, R::ZoH, F::Stream);
        {   // flush() does not close packets in 1.2.0: one is closed when it holds
            // 64 KiB as stored (after compression), so this one is uncompressed
            Case& c = add("multi_flat_packet", S::All, R::Flat, F::Packet);
            c.rows = 360;
            c.flush_every = 0;
        }
        auto addCrash = [&add](const std::string& name, RowCodec r, FileCodec f) {
            Case& c = add(name, Schema::All, r, f);
            c.crash = true;
            c.rows = 80;
            c.flush_every = 16;
            c.durable = 32;
        };
        addCrash("crash_zoh_streamlz4", R::ZoH, F::StreamLz4);
        addCrash("crash_zoh_packetlz4", R::ZoH, F::PacketLz4);
        return out;
    }();
    return all;
}

inline const Case& legacyCase(const std::string& name) {
    for (const Case& c : legacyCases()) {
        if (c.name == name) return c;
    }
    throw std::runtime_error("unknown golden case " + name);
}

/// Releases 1.3.0 and 1.4.3: every row codec x file codec, then `more`.
inline std::vector<std::string> currentHeaderCases(const std::vector<std::string>& more) {
    std::vector<std::string> out;
    for (const char* r : {"flat", "zoh", "delta"}) {
        for (const char* f : {"stream", "streamlz4", "packet", "packetlz4", "batch"}) {
            out.push_back(std::string("core_") + r + "_" + f);
        }
    }
    out.insert(out.end(), more.begin(), more.end());
    return out;
}

/// One of each further feature.
inline std::vector<std::string> currentHeaderFeatureCases() {
    return {"noindex_delta_batch", "level9_delta_batch", "emptypkt_delta_packet",
            "norows_delta_batch", "bool1_zoh_packetlz4", "double1_delta_batch",
            "bools70_zoh_batch", "names_delta_batch", "wide_zoh_packetlz4",
            "longstr_delta_batch", "crash_delta_batch", "crash_zoh_batch",
            "crash_flat_packet", "crash_delta_stream", "crash_delta_packetlz4"};
}

/// The core_* packet and batch files (flush() closes packets from 1.3.0 on), then `more`.
inline std::vector<std::string> currentHeaderMultiPacket(const std::vector<std::string>& more) {
    std::vector<std::string> out = more;
    for (const char* r : {"flat", "zoh", "delta"}) {
        for (const char* f : {"packet", "packetlz4", "batch"}) {
            out.push_back(std::string("core_") + r + "_" + f);
        }
    }
    return out;
}

/// 1.0 and 1.1: today's and every later reader must refuse these files.
inline const std::vector<Release>& refusedReleases() {
    static const std::vector<std::string> tiny{"tiny_flat_packetlz4", "tiny_zoh_packet"};
    static const std::vector<Release> r{
        // hardcoded 1.0.0, minor written from major
        {"1.0.0",       "1.1.0", {"uint8first_flat_packetlz4", "tiny_zoh_packet"}, {}},
        {"1.0.3",       "1.1.3", tiny, {}},   // same bug
        {"1.0.3_nogit", "0.0.0", tiny, {}},   // pybcsv's setup.py fallback
        {"1.1.0",       "1.1.0", tiny, {}},
        {"1.1.0_nogit", "1.0.3", tiny, {}},
        {"1.1.2",       "1.1.2", tiny, {}},
        {"1.1.2_nogit", "1.0.3", tiny, {}},
    };
    return r;
}

/// 1.2.0 and later: these files must be read.
inline const std::vector<Release>& readableReleases() {
    static const std::vector<Release> r{
        // 16-byte header; the format version 1.3.0 is a constant of the sources
        {"1.2.0", "1.3.0",
         {"core_flat_stream", "core_flat_streamlz4", "core_flat_packet", "core_flat_packetlz4",
          "core_zoh_stream", "core_zoh_streamlz4", "core_zoh_packet", "core_zoh_packetlz4",
          "level9_zoh_packetlz4", "level9_flat_streamlz4", "noindex_zoh_packetlz4",
          "norows_flat_packet", "norows_zoh_packetlz4", "norows_zoh_streamlz4", "bool1_flat_stream",
          "bool1_zoh_packetlz4", "string1_zoh_stream", "double1_flat_stream",
          "double1_zoh_packetlz4", "bools70_flat_packet", "wide_zoh_packetlz4",
          "longstr_flat_streamlz4", "longstr_zoh_packetlz4", "multi_flat_packet",
          "crash_flat_stream", "crash_flat_packet", "crash_zoh_streamlz4", "crash_zoh_packetlz4"},
         {"multi_flat_packet"}},
        // 24-byte header, format version 1.4.0
        {"1.3.0", "1.4.0", currentHeaderCases(currentHeaderFeatureCases()),
         currentHeaderMultiPacket({"emptypkt_delta_packet", "longstr_delta_batch", "noindex_delta_batch"})},
        // 1.4.0's headers are 1.4.3's except the C API and a charconv shim: a few files
        {"1.4.0", "1.4.0",
         {"core_flat_stream", "core_flat_packet", "core_zoh_streamlz4", "core_zoh_packetlz4",
          "core_delta_batch", "crash_delta_batch"},
         {"core_flat_packet", "core_zoh_packetlz4", "core_delta_batch"}},
        {"1.4.3", "1.4.0", currentHeaderCases(currentHeaderFeatureCases()),
         currentHeaderMultiPacket({"emptypkt_delta_packet", "longstr_delta_batch", "noindex_delta_batch"})},
        // 1.5.0 built without git: the header says 1.0.3, the layout is 1.5's.
        // The version bytes do not tell it apart from a 1.1 file.
        {"1.5.0_nogit", "1.0.3",
         {"core_flat_stream", "core_zoh_packetlz4", "core_delta_batch", "crash_delta_batch"},
         {"core_zoh_packetlz4", "core_delta_batch"}},
    };
    return r;
}

}  // namespace golden
