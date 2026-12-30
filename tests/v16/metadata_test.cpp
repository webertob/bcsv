/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 *
 * This file is part of the BCSV library.
 *
 * Licensed under the MIT License. See LICENSE file in the project root
 * for full license information.
 */

/** @file metadata_test.cpp  Keys, limits and payload of Metadata: docs/FORMAT.md section 5 and its examples. */

#include <bcsv/metadata.h>
#include <bcsv/metadata.hpp>
#include <bcsv/section.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <new>

#include "support/byte_strings.hpp"

// Counts what the current thread allocates with new, for the tests of hostile input. (ByteBuffer
// uses malloc and is not counted.) Sanitizers bring their own operator new and must keep it: the
// count then stays 0, and the fuzz target checks the memory with -rss_limit_mb.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define BCSV_TEST_SANITIZED
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define BCSV_TEST_SANITIZED
#endif
#endif
namespace {
thread_local size_t allocated_bytes = 0;
}
#ifndef BCSV_TEST_SANITIZED
// Not inlined: GCC otherwise sees free() meet a pointer from new and, in a
// Release build, rejects it as mismatched (-Werror=mismatched-new-delete).
// MSVC has no such warning and would object to the attribute here.
#ifdef __GNUC__
#define BCSV_TEST_NOINLINE __attribute__((noinline))
#else
#define BCSV_TEST_NOINLINE
#endif
BCSV_TEST_NOINLINE void* operator new(size_t size) {
    allocated_bytes += size;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
BCSV_TEST_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
BCSV_TEST_NOINLINE void operator delete(void* p, size_t) noexcept { std::free(p); }
#endif

namespace {

using namespace bcsv;
using bcsv_test::errorOf;
using bcsv_test::hex;
using bcsv_test::toHex;

constexpr size_t MIB = 1024 * 1024;

ByteBuffer encode(const Metadata& metadata) {
    ByteBuffer payload;
    metadata.encode(payload);
    return payload;
}

std::string decodeError(const ByteBuffer& payload) {
    const std::string error = errorOf([&] { Metadata::decode(payload); });
    const std::string prefix = "Invalid METADATA section: ";
    if (error.empty()) return "accepted";
    return error.starts_with(prefix) ? error.substr(prefix.size()) : "without prefix: " + error;
}

/// The key/value pair as the user sees it.
template<typename T>
void expectValue(const Metadata& metadata, std::string_view key, const T& expected) {
    const MetadataValue* value = metadata.find(key);
    ASSERT_NE(value, nullptr) << key;
    ASSERT_TRUE(std::holds_alternative<T>(*value)) << key;
    EXPECT_EQ(std::get<T>(*value), expected) << key;
}

/// Append an entry with a NULL value whose first `shared` bytes are those of the previous key.
void appendKey(ByteBuffer& payload, size_t shared, std::string_view key) {
    vleEncode<uint32_t, true>(static_cast<uint32_t>(shared), payload);
    vleEncode<uint32_t, true>(static_cast<uint32_t>(key.size() - shared), payload);
    const auto suffix = std::as_bytes(std::span(key)).subspan(shared);
    payload.insert(payload.end(), suffix.begin(), suffix.end());
    payload.resize(payload.size() + 2);
    payload[payload.size() - 2] = payload[payload.size() - 1] = std::byte{0};
}

ByteBuffer countOf(size_t count) {
    ByteBuffer payload(4);
    const auto value = static_cast<uint32_t>(count);
    std::memcpy(payload.data(), &value, sizeof(value));
    return payload;
}

/// Payload with NULL values, to get keys that set() refuses.
ByteBuffer payloadOf(const std::vector<std::string>& sorted_keys) {
    ByteBuffer payload = countOf(sorted_keys.size());
    std::string_view previous;
    for (const auto& key : sorted_keys) {
        appendKey(payload, static_cast<size_t>(std::ranges::mismatch(key, previous).in1 - key.begin()), key);
        previous = key;
    }
    return payload;
}

// --- examples of FORMAT.md section 9 ---------------------------------------------------------

void expectExample(const Metadata& metadata, std::string_view section_hex) {
    const ByteBuffer expected = hex(section_hex);
    ByteBuffer section;
    encodeSection(SectionId::METADATA, encode(metadata), section);
    EXPECT_EQ(toHex(section), toHex(expected));

    const std::span<const std::byte> bytes(expected);
    const auto head = SectionHead::parse(bytes.first<SectionHead::SIZE>(), SectionId::METADATA,
                                         MAX_METADATA_BYTES, bytes.size() - SectionHead::SIZE);
    ByteBuffer payload;
    decodeSection(bytes, head, payload);
    EXPECT_EQ(toHex(encode(Metadata::decode(payload))), toHex(payload));
}

TEST(Metadata, FormatExampleHeader) {
    Metadata metadata;
    metadata.set("run", int64_t{-2});
    metadata.set("ok", true);
    metadata.setColumn(2, "unit", "m/s");
    metadata.setColumn(0, "unit", "ms");
    expectExample(metadata,
        "02 00 00 00 35 00 00 00 35 00 00 00"
        "04 00 00 00"
        "00 3c 62 63 73 76 2e 63 6f 6c 2e 30 2e 75 6e 69 74 05 08 6d 73"
        "24 18 32 2e 75 6e 69 74 05 0c 6d 2f 73"
        "00 08 6f 6b 01 04 01"
        "00 0c 72 75 6e 02 04 03"
        "db 50 11 a5 89 a3 a4 e8");
}

TEST(Metadata, FormatExampleFooter) {
    Metadata metadata;
    metadata.set("rows_ok", uint64_t{5});
    expectExample(metadata,
        "02 00 00 00 10 00 00 00 10 00 00 00 01 00 00 00 00 1c 72 6f 77 73 5f 6f 6b 03 04 05"
        "fd bf c3 4f 28 93 48 66");
}

// --- content ---------------------------------------------------------------------------------

TEST(Metadata, RoundTripOfAllTypes) {
    constexpr int64_t  IMIN = std::numeric_limits<int64_t>::min(), IMAX = std::numeric_limits<int64_t>::max();
    constexpr uint64_t UMAX = std::numeric_limits<uint64_t>::max();
    Metadata in;
    in.set("null", std::monostate{});
    in.set("bool", false);
    for (const int64_t v : {int64_t{0}, int64_t{-1}, int64_t{127}, int64_t{128}, int64_t{-129}, IMIN, IMAX}) {
        in.set("int " + std::to_string(v), v);
    }
    for (const uint64_t v : {uint64_t{0}, uint64_t{255}, uint64_t{256}, uint64_t{1} << 56, UMAX}) {
        in.set("uint " + std::to_string(v), v);
    }
    in.set("double", -0.5);
    in.set("nan", std::nan(""));
    in.set("string", "gr\xC3\xBC\xC3\x9F");
    in.set("empty string", "");
    in.set("json", Json{"{\"a\": [1, 2]}"});
    in.set("bytes", std::vector<std::byte>{std::byte{0}, std::byte{0xFF}});
    in.set("long string", std::string(100'000, 'x'));

    const Metadata out = Metadata::decode(encode(in));
    ASSERT_EQ(out.size(), in.size());
    EXPECT_EQ(toHex(encode(out)), toHex(encode(in)));
    expectValue(out, "null", std::monostate{});
    expectValue(out, "bool", false);
    expectValue(out, "int -129", int64_t{-129});
    expectValue(out, "int " + std::to_string(IMIN), IMIN);
    expectValue(out, "int " + std::to_string(IMAX), IMAX);
    expectValue(out, "uint 256", uint64_t{256});
    expectValue(out, "uint " + std::to_string(UMAX), UMAX);
    expectValue(out, "double", -0.5);
    EXPECT_TRUE(std::isnan(std::get<double>(*out.find("nan"))));
    expectValue(out, "string", std::string("gr\xC3\xBC\xC3\x9F"));
    expectValue(out, "empty string", std::string());
    expectValue(out, "json", Json{"{\"a\": [1, 2]}"});
    expectValue(out, "bytes", std::vector<std::byte>{std::byte{0}, std::byte{0xFF}});
    expectValue(out, "long string", std::string(100'000, 'x'));
}

TEST(Metadata, EqualContentGivesEqualBytes) {
    Metadata a, b;
    // Sorted by unsigned bytes: a UTF-8 lead byte comes after every ASCII character.
    const std::vector<std::string> keys{"a", "ab", "abc", "b", "z", "\xC3\xA4"};
    for (size_t i = 0; i < keys.size(); ++i) a.set(keys[i], uint64_t{i});
    b.set("removed", true);
    for (size_t i = keys.size(); i-- > 0;) b.set(keys[i], "replaced");
    for (size_t i = keys.size(); i-- > 0;) b.set(keys[i], uint64_t{i});
    EXPECT_TRUE(b.erase("removed"));
    EXPECT_FALSE(b.erase("removed"));
    EXPECT_EQ(toHex(encode(a)), toHex(encode(b)));
    for (size_t i = 0; i < keys.size(); ++i) EXPECT_EQ(b[i].first, keys[i]);
    EXPECT_EQ(b.find("aa"), nullptr);
    EXPECT_EQ(b.find("\xC3\xA5"), nullptr);
}

TEST(Metadata, EmptyHasNoEncoding) {
    ByteBuffer payload;
    EXPECT_THROW(Metadata().encode(payload), std::logic_error);
    EXPECT_TRUE(payload.empty());
}

TEST(Metadata, CopyAndMove) {
    const std::string big(20 * MIB, 'x');   // fits once, not twice
    Metadata a;
    a.set("k", big);
    Metadata b = a;
    EXPECT_EQ(a.size(), 1u);
    Metadata c = std::move(a);
    a.set("other", big);   // moved-from: empty, and nothing counted
    EXPECT_EQ(a.size(), 1u);
    a = std::move(c);
    EXPECT_NE(a.find("k"), nullptr);
    c.set("k", big);
    b = Metadata();
    b.set("other", big);
    EXPECT_THROW(a.set("other", big), std::invalid_argument);   // the count moved along
    a = b;
    EXPECT_THROW(a.set("k", big), std::invalid_argument);
    EXPECT_EQ(b.size(), 1u);
}

TEST(Metadata, SetRejectsWhatAFileCannotHold) {
    Metadata m;
    m.set(std::string(1024, 'k'), 1.0);
    const std::string before = toHex(encode(m));
    EXPECT_THROW(m.set("", 1.0), std::invalid_argument);
    EXPECT_THROW(m.set(std::string(1025, 'k'), 1.0), std::invalid_argument);
    EXPECT_THROW(m.set(std::string("a\0b", 3), 1.0), std::invalid_argument);
    EXPECT_THROW(m.set("\xFF", 1.0), std::invalid_argument);
    EXPECT_THROW(m.set("k", "\xFF"), std::invalid_argument);
    EXPECT_THROW(m.set("k", Json{"\xFF"}), std::invalid_argument);
    EXPECT_EQ(toHex(encode(m)), before);
}

TEST(Metadata, Utf8) {
    for (const char* good : {"", "a", "\x7F", "\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80",
                             "\xEF\xBF\xBF", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF", "a\xC3\xA4z"}) {
        EXPECT_TRUE(detail::isUtf8(good)) << good;
    }
    for (const char* bad : {"\x80", "\xBF", "\xC0\x80", "\xC1\xBF", "\xC3", "\xC3z", "\xE0\x9F\xBF", "\xE2\x82",
                            "\xED\xA0\x80", "\xED\xBF\xBF", "\xE2\x82z", "\xF0\x8F\xBF\xBF", "\xF0\x9F\x98",
                            "\xF0\x9F\x98z", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF"}) {
        EXPECT_FALSE(detail::isUtf8(bad)) << toHex(std::as_bytes(std::span(std::string_view(bad))));
    }
}

// --- reserved keys and columns ---------------------------------------------------------------

TEST(Metadata, ReservedKeysMustBeRegistered) {
    Metadata m;
    m.set("bcsv.col.0.unit", "s");
    m.set("bcsv.col.65534.description", "last");
    for (const char* hint : {"index", "volatile", "monotonic", "ordered", "source_nullable"}) m.setColumn(7, hint, true);
    m.setColumn(7, "nulls_filled", uint64_t{3});
    for (const char* name : {"source_path", "source_sha256", "converter", "null_policy"}) {
        m.set(std::string("bcsv.provenance.") + name, "text");
    }
    m.set("bcsv", 1.0);   // not reserved: no dot
    EXPECT_EQ(m.size(), 13u);

    for (const char* key : {"bcsv.", "bcsv.other", "bcsv.col.", "bcsv.col.unit", "bcsv.col.1", "bcsv.col.1.",
                            "bcsv.col..unit", "bcsv.col.01.unit", "bcsv.col.00.unit", "bcsv.col.-1.unit",
                            "bcsv.col.+1.unit", "bcsv.col. 1.unit", "bcsv.col.1x.unit", "bcsv.col.1.Unit",
                            "bcsv.col.1.unit.x", "bcsv.col.99999999999999999999999.unit", "bcsv.provenance.",
                            "bcsv.provenance.other", "bcsv.provenance.source_path.x"}) {
        EXPECT_THROW(m.set(key, "s"), std::invalid_argument) << key;
    }
    EXPECT_THROW(m.set("bcsv.provenance.converter", Json{"{}"}), std::invalid_argument);
    EXPECT_THROW(m.setColumn(0, "unit", true), std::invalid_argument);
    EXPECT_THROW(m.setColumn(0, "unit", Json{"s"}), std::invalid_argument);
    EXPECT_THROW(m.setColumn(0, "index", uint64_t{1}), std::invalid_argument);
    EXPECT_THROW(m.setColumn(0, "nulls_filled", int64_t{1}), std::invalid_argument);
    EXPECT_EQ(m.size(), 13u);
    // A decoder takes them all.
    EXPECT_EQ(Metadata::decode(payloadOf({"bcsv.other", "bcsv.provenance.other"})).size(), 2u);

    EXPECT_TRUE(Metadata::isReserved("bcsv.x"));
    EXPECT_FALSE(Metadata::isReserved("bcsv"));
    EXPECT_EQ(*m.column(0, "unit"), MetadataValue("s"));
    EXPECT_EQ(m.column(1, "unit"), nullptr);
}

std::vector<std::string> keysOf(const Metadata& metadata) {
    std::vector<std::string> keys;
    for (const auto& entry : metadata) keys.push_back(entry.first);
    return keys;
}

TEST(Metadata, SelectColumnsRenumbersAlsoUnknownAttributes) {
    const std::vector<std::string> all{"bcsv.col.007.x", "bcsv.col.1.future", "bcsv.col.1.unit", "bcsv.col.10.unit",
                                       "bcsv.col.2.unit", "bcsv.new", "user"};
    const Metadata source = Metadata::decode(payloadOf(all));
    ASSERT_EQ(keysOf(source), all);

    std::vector<size_t> identity(11);
    for (size_t i = 0; i < identity.size(); ++i) identity[i] = i;
    EXPECT_EQ(keysOf(source.selectColumns(identity)), all);

    // Output: 0 <- 10, 1 <- none, 2 <- 1, 3 <- 1. Column 2 is gone; the malformed key stays.
    const Metadata selected = source.selectColumns(std::vector<size_t>{10, SIZE_MAX, 1, 1});
    EXPECT_EQ(keysOf(selected), (std::vector<std::string>{"bcsv.col.0.unit", "bcsv.col.007.x", "bcsv.col.2.future",
                                                          "bcsv.col.2.unit", "bcsv.col.3.future", "bcsv.col.3.unit",
                                                          "bcsv.new", "user"}));
    EXPECT_EQ(keysOf(Metadata::decode(encode(selected))), keysOf(selected));
    EXPECT_EQ(keysOf(source.selectColumns({})), (std::vector<std::string>{"bcsv.col.007.x", "bcsv.new", "user"}));
}

TEST(Metadata, SelectColumnsKeepsTheLimits) {
    Metadata big;
    big.setColumn(0, "description", std::string(20 * MIB, 'x'));
    EXPECT_EQ(big.selectColumns(std::vector<size_t>{SIZE_MAX, 0}).size(), 1u);
    EXPECT_THROW(big.selectColumns(std::vector<size_t>{0, 0}), std::invalid_argument);

    // The number of the column gets one digit longer.
    const Metadata long_key = Metadata::decode(payloadOf({"bcsv.col.9." + std::string(1024 - 11, 'x')}));
    std::vector<size_t> sources(11, SIZE_MAX);
    sources[8] = 9;
    EXPECT_EQ(long_key.selectColumns(sources).size(), 1u);
    sources[10] = 9;
    EXPECT_THROW(long_key.selectColumns(sources), std::invalid_argument);
}

// --- size limit ------------------------------------------------------------------------------

TEST(Metadata, SizeLimitIsExactAndTheSameOnBothSides) {
    const size_t fits = MAX_METADATA_BYTES - METADATA_ENTRY_COST - 1;
    Metadata m;
    EXPECT_THROW(m.set("k", std::string(fits + 1, 'x')), std::invalid_argument);
    EXPECT_TRUE(m.empty());
    m.set("k", std::string(fits, 'x'));
    ByteBuffer payload = encode(m);
    EXPECT_EQ(Metadata::decode(payload).size(), 1u);
    EXPECT_THROW(m.set("l", std::monostate{}), std::invalid_argument);

    // Replacing and erasing give the space back.
    m.set("k", std::string(fits - 65, 'x'));
    m.set("l", std::monostate{});
    EXPECT_EQ(Metadata::decode(encode(m)).size(), 2u);
    EXPECT_TRUE(m.erase("k"));
    m.set("k", std::string(fits - 65, 'x'));
    EXPECT_THROW(m.set("k", std::string(fits - 64, 'x')), std::invalid_argument);

    // One byte more in the file: value length and value.
    const size_t length_at = 4 + 1 + 1 + 1 + 1;
    uint32_t length;
    std::memcpy(&length, payload.data() + length_at, 4);
    length += 4;
    std::memcpy(payload.data() + length_at, &length, 4);
    payload.push_back(std::byte{'x'});
    EXPECT_EQ(decodeError(payload), "content too large");
}

TEST(Metadata, FiveAttributesOnEveryColumnFit) {
    std::vector<std::string> numbers;
    for (size_t i = 0; i < 65'535; ++i) numbers.push_back(std::to_string(i));
    std::ranges::sort(numbers);   // the order of the keys, so that set() only appends
    Metadata m;
    for (const auto& number : numbers) {
        const std::string prefix = "bcsv.col." + number + ".";
        m.set(prefix + "description", "0123456789");
        m.set(prefix + "index", true);
        m.set(prefix + "monotonic", false);
        m.set(prefix + "ordered", true);
        m.set(prefix + "unit", "m/s");
    }
    const Metadata out = Metadata::decode(encode(m));
    EXPECT_EQ(out.size(), 5u * 65'535u);
    EXPECT_EQ(*out.column(65'534, "unit"), MetadataValue("m/s"));
}

/// Decode a bomb through its section and check what it costs.
void expectBombRefused(const ByteBuffer& payload, size_t max_section_size, size_t max_allocated) {
    ByteBuffer section;
    encodeSection(SectionId::METADATA, payload, section);
    EXPECT_LE(section.size(), max_section_size);

    const std::span<const std::byte> bytes(section);
    const auto head = SectionHead::parse(bytes.first<SectionHead::SIZE>(), SectionId::METADATA,
                                         MAX_METADATA_BYTES, bytes.size() - SectionHead::SIZE);
    ByteBuffer raw;
    decodeSection(bytes, head, raw);
    const size_t before = allocated_bytes;
    EXPECT_EQ(decodeError(raw), "content too large");
    EXPECT_LE(allocated_bytes - before, max_allocated);
}

/// `count` sorted keys: `prefix`, then a number in base 26 with the digits a to z.
ByteBuffer countedKeys(size_t count, const std::string& prefix) {
    ByteBuffer payload = countOf(count);
    std::string key = prefix + "aaaaa";
    size_t changed = 0;
    for (size_t i = 0; i < count; ++i) {
        appendKey(payload, changed, key);
        for (changed = key.size() - 1; key[changed] == 'z'; --changed) key[changed] = 'a';
        ++key[changed];
    }
    return payload;
}

TEST(Metadata, BombsAreRefusedWithBoundedMemory) {
    const std::string prefix(998, 'k');
    // Entries of 6 bytes that stand for keys of 1003 bytes: 1478 MiB in memory without the limit.
    expectBombRefused(countedKeys(1'395'890, prefix), 100'000, 1000);
    // As many as could fit by their number: refused when the keys reach the limit.
    const size_t most = MAX_METADATA_BYTES / (METADATA_ENTRY_COST + 1);
    expectBombRefused(countedKeys(most, prefix), 100'000, most * sizeof(Metadata::Entry) + 2 * MAX_METADATA_BYTES);
    // Entries of 5 bytes: 167 MiB without the charge per entry.
    expectBombRefused(countedKeys(1'700'000, ""), 100'000, 1000);
}

// --- every rejection of FORMAT.md section 5 --------------------------------------------------

TEST(Metadata, RejectsPayload) {
    EXPECT_EQ(decodeError(hex("01000000 00 04 61 00 00")), "accepted");
    struct Case { const char* payload; const char* reason; };
    for (const auto& [payload, reason] : std::initializer_list<Case>{
        // count
        {"",                                             "truncated entry"},
        {"010000",                                       "truncated entry"},
        {"00000000",                                     "wrong number of entries"},
        {"00000000 00 04 61 00 00",                      "wrong number of entries"},
        {"02000000 00 04 61 00 00",                      "wrong number of entries"},
        {"ffffffff 00 04 61 00 00",                      "wrong number of entries"},
        // key structure
        {"02000000 00 04 61 00 00 04 00 00 00 00",       "duplicate key"},
        {"01000000 04 04 61 00 00",                      "key shares more than the previous key has"},
        {"02000000 00 04 61 00 00 08 04 62 00 00",       "key shares more than the previous key has"},
        {"02000000 00 04 62 00 00 00 04 61 00 00",       "keys not sorted"},
        {"02000000 00 04 61 00 00 00 04 61 00 00",       "keys not sorted"},
        {"02000000 00 04 61 00 00 00 08 61 62 00 00",    "keys not sorted"},   // shared too short
        {"02000000 00 08 6162 00 00 04 04 61 00 00",     "keys not sorted"},
        {"02000000 00 08 c3a4 00 00 00 04 61 00 00",     "keys not sorted"},   // unsigned bytes
        // key text
        {"01000000 00 04 00 00 00",                      "key is not UTF-8 or contains NUL"},
        {"01000000 00 04 ff 00 00",                      "key is not UTF-8 or contains NUL"},
        {"02000000 00 08 c3a4 00 00 04 04 ff 00 00",     "key is not UTF-8 or contains NUL"},
        // unneeded bytes in vle
        {"01000000 0100 04 61 00 00",                    "number is not in its shortest form"},
        {"01000000 00 0500 61 00 00",                    "number is not in its shortest form"},
        {"01000000 00 060000 61 00 00",                  "number is not in its shortest form"},
        {"01000000 00 04 61 00 03000000",                "number is not in its shortest form"},
        // values
        {"01000000 00 04 61 08 00",                      "unknown value type"},
        {"01000000 00 04 61 ff 00",                      "unknown value type"},
        {"01000000 00 04 61 00 04 00",                   "wrong value length"},
        {"01000000 00 04 61 01 00",                      "wrong value length"},
        {"01000000 00 04 61 01 08 0100",                 "wrong value length"},
        {"01000000 00 04 61 01 04 02",                   "BOOL is not 0 or 1"},
        {"01000000 00 04 61 02 00",                      "wrong value length"},
        {"01000000 00 04 61 03 24 010203040506070809",   "wrong value length"},
        {"01000000 00 04 61 02 08 0100",                 "number is not in its shortest form"},
        {"01000000 00 04 61 03 08 0000",                 "number is not in its shortest form"},
        {"01000000 00 04 61 04 1c 01020304050607",       "wrong value length"},
        {"01000000 00 04 61 05 04 ff",                   "value is not UTF-8"},
        {"01000000 00 04 61 06 08 c328",                 "value is not UTF-8"},
        // end
        {"01000000 00 14 61 00 00",                      "truncated entry"},
        {"01000000 00 04 61 07 08 00",                   "truncated entry"},
        {"01000000 00 04 61 00 01",                      "truncated entry"},
        {"01000000 00 04 61 07 ffffffff",                "content too large"},
        {"01000000 00 04 61 00 00 00",                   "bytes left over"},
    }) {
        EXPECT_EQ(decodeError(hex(payload)), reason) << payload;
    }
}

TEST(Metadata, RejectsLongKeys) {
    EXPECT_EQ(decodeError(payloadOf({std::string(1024, 'k')})), "accepted");
    EXPECT_EQ(decodeError(payloadOf({std::string(1025, 'k')})), "key too long");
    EXPECT_EQ(decodeError(payloadOf({std::string(1024, 'k'), std::string(1025, 'k')})), "key too long");
}

TEST(Metadata, RejectsEveryTruncation) {
    Metadata m;
    m.setColumn(3, "unit", "km/h");
    m.set("number", uint64_t{70'000});
    m.set("text", std::string(100, 'x'));
    const ByteBuffer good = encode(m);
    for (size_t size = 0; size < good.size(); ++size) {
        EXPECT_NE(decodeError(ByteBuffer(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size))), "accepted")
            << size;
    }
}

} // namespace
