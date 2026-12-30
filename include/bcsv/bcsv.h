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
 * @file bcsv.h
 * @brief Binary CSV (BCSV) Library - Main Header with Declarations
 * 
 * A C++20 binary-CSV library for reading and writing structured data with
 * type safety, compression support, and efficient I/O operations.  The C++
 * API is header-only; CMake (or the release include archive) generates the
 * version header, and the bundled LZ4, xxHash and zstd sources are compiled/linked.
 * 
 * This header includes all BCSV component declarations:
 * - FileHeader: Binary file header management
 * - ColumnLayout: Column definitions and metadata
 * - Row: Individual data rows
 * - Packet: Data packet abstraction
 * - Reader: Template-based file reading
 * - Writer: Template-based file writing
 */

#include <string>

// Core definitions first
#include "definitions.h"

// Core component declarations
#include "file_header.h"
#include "layout.h"
#include "layout_guard.h"
#include "metadata.h"
#include "packet_header.h"
#include "reader.h"
#include "row.h"
#include "codec_row/row_codec_flat001.h"        // Flat001 codec
#include "codec_row/row_codec_zoh001.h"         // ZoH001 codec
#include "codec_row/row_codec_delta002.h"       // Delta row codec
#include "codec_row/row_codec_delta003.h"       // Delta row codec without cost for idle columns
#include "codec_row/row_codec_dispatch.h"       // Runtime dispatch
#include "codec_file/file_codec_concept.h"      // FileCodec concept + sentinels
#include "codec_file/file_codec_stream001.h"    // Stream-raw file codec
#include "codec_file/file_codec_stream_lz4_001.h" // Stream-LZ4 file codec
#include "codec_file/file_codec_packet001.h"    // Packet-raw file codec
#include "codec_file/file_codec_packet_lz4_001.h" // Packet-LZ4 file codec
#ifdef BCSV_HAS_BATCH_CODEC
#include "codec_file/file_codec_packet_batch001.h" // Batch async file codec, LZ4 or zstd
#endif
#include "codec_file/file_codec_dispatch.h"     // FileCodec runtime dispatch
#include "row_visitors.h"  // Row visitor pattern concepts and helpers
#include "writer.h"
#include "codec_names.h"
#include "file_convert.h"           // convertFile()
#include "reader_concept.h"          // ReaderConcept
#include "writer_concept.h"          // WriterConcept
#include "csv_writer.h"              // CsvWriter
#include "csv_reader.h"              // CsvReader

// Include implementations
#include "bcsv.hpp"
#include "column_name_index.hpp"
#include "file_header.hpp"
#include "layout.hpp"
#include "metadata.hpp"
#include "reader.hpp"
#include "row.hpp"
#include "codec_row/row_codec_flat001.hpp"      // Flat001 codec implementation
#include "codec_row/row_codec_zoh001.hpp"       // ZoH001 codec implementation
#include "codec_row/row_codec_delta002.hpp"     // Delta row codec implementation
#include "codec_row/row_codec_delta003.hpp"     // Delta003 codec implementation
#include "writer.hpp"
#include "file_convert.hpp"
#include "csv_writer.hpp"         // CsvWriter implementation
#include "csv_reader.hpp"         // CsvReader implementation
