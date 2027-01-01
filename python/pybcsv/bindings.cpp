/*
 * Copyright (c) 2025-2026 Tobias Weber <weber.tobias.md@gmail.com>
 * 
 * This file is part of the BCSV library.
 * 
 * Licensed under the MIT License. See LICENSE file in the project root 
 * for full license information.
 */

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/filesystem.h>
#include <nanobind/ndarray.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <ctime>
#include <limits>
#include <optional>
#include <utility>
#include <variant>
#include <vector>
#include <string>
#include <bcsv/bcsv.h>
#include <bcsv/sampler/sampler.h>
#include <bcsv/sampler/sampler.hpp>

namespace nb = nanobind;
using namespace nanobind::literals;

// ── Arrow C Data Interface (ABI structs) ───────────────────────────────
// Standardized by Apache Arrow — these structs define the binary interface
// for zero-copy exchange. See https://arrow.apache.org/docs/format/CDataInterface.html

extern "C" {

struct ArrowSchema {
    const char*          format;
    const char*          name;
    const char*          metadata;
    int64_t              flags;
    int64_t              n_children;
    struct ArrowSchema** children;
    struct ArrowSchema*  dictionary;
    void (*release)(struct ArrowSchema*);
    void* private_data;
};

struct ArrowArray {
    int64_t             length;
    int64_t             null_count;
    int64_t             offset;
    int64_t             n_buffers;
    int64_t             n_children;
    const void**        buffers;
    struct ArrowArray** children;
    struct ArrowArray*  dictionary;
    void (*release)(struct ArrowArray*);
    void* private_data;
};

} // extern "C"

// ── Type dispatch macro ────────────────────────────────────────────────
// Expands a per-type ACTION(CppType, EnumValue) for all types but STRING.
// STRING needs special handling at each call site.
#define BCSV_FOR_EACH_NUMERIC_TYPE(ACTION)     \
    ACTION(bool, bcsv::ColumnType::BOOL)       \
    ACTION(int8_t, bcsv::ColumnType::INT8)     \
    ACTION(int16_t, bcsv::ColumnType::INT16)   \
    ACTION(int32_t, bcsv::ColumnType::INT32)   \
    ACTION(int64_t, bcsv::ColumnType::INT64)   \
    ACTION(uint8_t, bcsv::ColumnType::UINT8)   \
    ACTION(uint16_t, bcsv::ColumnType::UINT16) \
    ACTION(uint32_t, bcsv::ColumnType::UINT32) \
    ACTION(uint64_t, bcsv::ColumnType::UINT64) \
    ACTION(float, bcsv::ColumnType::FLOAT)     \
    ACTION(double, bcsv::ColumnType::DOUBLE)   \
    ACTION(bcsv::float16, bcsv::ColumnType::FLOAT16)         \
    ACTION(bcsv::float8_e4m3, bcsv::ColumnType::FLOAT8_E4M3) \
    ACTION(bcsv::float8_e5m2, bcsv::ColumnType::FLOAT8_E5M2)

namespace {

    constexpr size_t COLUMN_TYPES = std::variant_size_v<bcsv::ValueType>;

    /// What numpy and Arrow buffers hold for a column of type T. They have no 8-bit float;
    /// float holds one exactly.
    template<typename T>
    using BufferItem = std::conditional_t<bcsv::detail::is_small_float_v<T> && sizeof(T) == 1, float, T>;

    /// True if `stored`, made from the number d, is infinity or NaN because d was too large.
    template<typename T>
    bool is_too_large(double d, T stored) noexcept {
        const double s = static_cast<double>(stored);
        return !std::isfinite(s) && s != d && !std::isnan(d);
    }

    // ── Row → Python helpers ───────────────────────────────────────────

    template<typename RowType>
    [[nodiscard]] inline nb::object extract_column_value(
        const RowType& row, size_t col, bcsv::ColumnType ct) {
        switch (ct) {
#define X(T, E) \
    case E:                                                                      \
        if constexpr (bcsv::detail::is_small_float_v<T>)                         \
            return nb::cast(static_cast<float>(row.template get<T>(col)));       \
        else                                                                     \
            return nb::cast(row.template get<T>(col));
            BCSV_FOR_EACH_NUMERIC_TYPE(X)
#undef X
            case bcsv::ColumnType::STRING:
                return nb::cast(row.template get<std::string>(col));
            default:
                throw std::runtime_error("Unsupported column type");
        }
    }

    template<typename RowType>
    [[nodiscard]] nb::list row_to_list(const RowType& row, const bcsv::Layout& layout) {
        const size_t n = layout.columnCount();
        nb::list     result;
        for (size_t i = 0; i < n; ++i)
            result.append(extract_column_value(row, i, layout.columnType(i)));
        return result;
    }

    // ── Python → Row helpers ───────────────────────────────────────────

    /// "Column 'speed' (INT8)", the type spelled as in pybcsv.ColumnType.
    std::string column_label(const std::string& name, bcsv::ColumnType ct) {
        std::string type(bcsv::toString(ct));
        std::transform(type.begin(), type.end(), type.begin(), ::toupper);
        return "Column '" + name + "' (" + type + ")";
    }

    // Floating-point columns; integer and BOOL columns go through exact_scalar().
    double convert_float(const nb::object& value, bcsv::ColumnType ct) {
        try {
            return nb::cast<double>(value);
        } catch (const nb::cast_error&) {
            if (nb::isinstance<nb::int_>(value))
                return static_cast<double>(nb::cast<int64_t>(value));
            if (nb::isinstance<nb::str>(value)) {
                std::string s = nb::cast<std::string>(value);
                try {
                    size_t pos = 0;
                    const double d = std::stod(s, &pos);
                    if (s.find_first_not_of(" \t\r\n\f\v", pos) != std::string::npos)
                        throw std::invalid_argument(s);      // "2.5abc", "1,5"
                    return d;
                } catch (const std::out_of_range&) {
                    throw std::runtime_error("Value out of range for " + std::string(bcsv::toString(ct)) + ": " + s);
                } catch (const std::invalid_argument&) {
                    throw std::runtime_error("Invalid numeric string for " + std::string(bcsv::toString(ct)) + ": " + s);
                }
            }
            throw std::runtime_error("Cannot convert to " + std::string(bcsv::toString(ct)));
        }
    }

    // ── Fast path for the exact builtin types ──────────────────────────
    //
    // On a wide row, write_row() is dominated by per-value conversion, not by
    // the codec: nb::cast<T>() sets up a cleanup list per value, and every
    // value went through the generic switch above.  The four exact builtin
    // types that real callers pass (float, int, bool, str — what
    // ndarray.tolist() and struct.unpack produce) are converted here with
    // the same CPython calls nanobind's casters make under convert=true, so
    // every value accepted here is stored bit-identically to the generic
    // path.  Anything else — subclasses, numpy scalars, out-of-range ints,
    // strings for numeric columns, non-str for string columns, over-long
    // strings — returns false and takes the generic path, with its
    // conversions and error messages.
    //
    // None of these calls can run Python code (exact types only), so the
    // borrowed list items stay valid for the duration of the fast path.

    template<typename T>
    BCSV_ALWAYS_INLINE bool fast_scalar(PyObject* o, T& out) noexcept {
        if constexpr (std::is_same_v<T, bool>) {
            // nanobind's bool caster accepts exactly True/False.
            if (o == Py_True)  { out = true;  return true; }
            if (o == Py_False) { out = false; return true; }
            return false;
        } else if constexpr (bcsv::detail::is_float_v<T>) {
            // load_f64/load_f32 under convert: PyFloat_AsDouble, then (T).
            // For an exact int that is int.__float__ == PyLong_AsDouble.
            double d;
            if (PyFloat_CheckExact(o)) {
#if defined(Py_LIMITED_API)
                d = PyFloat_AsDouble(o);
#else
                d = PyFloat_AS_DOUBLE(o);
#endif
            } else if (PyLong_CheckExact(o)) {
                d = PyLong_AsDouble(o);
                if (d == -1.0 && PyErr_Occurred()) { PyErr_Clear(); return false; }
            } else {
                return false;
            }
            out = static_cast<T>(d);
            return !is_too_large(d, out);
        } else {
            // nanobind's load_int_exact: accept iff the value fits T.
            // Values outside long long (incl. uint64 >= 2**63) fall back.
            if (!PyLong_CheckExact(o)) return false;
            int overflow = 0;
            const long long v = PyLong_AsLongLongAndOverflow(o, &overflow);
            if (overflow != 0) return false;
            if (v == -1 && PyErr_Occurred()) { PyErr_Clear(); return false; }
            if constexpr (std::is_unsigned_v<T>) {
                if (v < 0) return false;
                if constexpr (sizeof(T) < sizeof(long long))
                    if (static_cast<unsigned long long>(v) > std::numeric_limits<T>::max()) return false;
            } else if constexpr (sizeof(T) < sizeof(long long)) {
                if (v < std::numeric_limits<T>::min() || v > std::numeric_limits<T>::max()) return false;
            }
            out = static_cast<T>(v);
            return true;
        }
    }

    // ── Values a column cannot hold: an error, never another value ─────

    constexpr bool is_exact_type(bcsv::ColumnType ct) noexcept {
        return ct <= bcsv::ColumnType::INT64;   // BOOL and the integers
    }

    [[noreturn]] void raise_not_storable(const std::string& name, bcsv::ColumnType ct,
                                         nb::handle value, std::optional<size_t> row = {}) {
        std::string text = "?";
        if (PyObject* a = PyObject_ASCII(value.ptr()))      // repr() may hold surrogates
            text = nb::cast<std::string>(nb::steal(a));
        else
            PyErr_Clear();
        if (text.size() > 100) text = text.substr(0, 100) + "...";
        throw std::runtime_error(column_label(name, ct) + ": cannot store " + text +
                                 (is_exact_type(ct) ? " exactly" : ", it is out of range") +
                                 (row ? " (row " + std::to_string(*row) + ")" : ""));
    }

    /// The value of a Python scalar as T (an integer type or bool), or nothing
    /// if T cannot hold exactly that value.
    template<typename T>
    std::optional<T> exact_scalar(const nb::object& value) {
        static_assert(std::is_integral_v<T>);
        constexpr bool is_bool = std::is_same_v<T, bool>;
        PyObject* o = value.ptr();
        T out;
        if (fast_scalar<T>(o, out)) return out;
        if (PyFloat_Check(o)) {
            const double d  = PyFloat_AsDouble(o);
            const double lo = static_cast<double>(std::numeric_limits<T>::min());
            const double hi = std::ldexp(1.0, std::numeric_limits<T>::digits);   // max + 1
            if (d >= lo && d < hi && d == std::trunc(d)) return static_cast<T>(d);   // not NaN
            return std::nullopt;
        }
        if (PyUnicode_Check(o)) {
            std::string s = nb::cast<std::string>(value);
            if constexpr (is_bool) {
                std::transform(s.begin(), s.end(), s.begin(), ::tolower);
                if (s == "true" || s == "1")  return true;
                if (s == "false" || s == "0") return false;
            } else {
                try {
                    size_t pos = 0;
                    const long long v = std::stoll(s, &pos);
                    // Only a zero fraction ("3.0") and blanks may follow.
                    if (pos < s.size() && s[pos] == '.')
                        pos = std::min(s.find_first_not_of('0', pos + 1), s.size());
                    if (s.find_first_not_of(" \t\r\n\f\v", pos) == std::string::npos &&
                        std::in_range<T>(v))
                        return static_cast<T>(v);
                } catch (const std::logic_error&) {}   // not a number, or beyond long long
            }
            return std::nullopt;
        }
        if constexpr (is_bool) {
            int overflow = 0;
            if (PyLong_Check(o)) {
                const long long v = PyLong_AsLongLongAndOverflow(o, &overflow);
                if (overflow == 0 && (v == 0 || v == 1)) return v == 1;
            }
        } else if (PyIndex_Check(o)) {   // int, numpy integers, anything with __index__
            if (nb::try_cast<T>(value, out)) return out;
        }
        return std::nullopt;
    }

    /// Exact str into a STRING column.  Same UTF-8 bytes nanobind's
    /// std::string caster produces (PyUnicode_AsUTF8AndSize), read in place:
    /// no temporary std::string, and an unchanged value (a constant column)
    /// is not even re-assigned.
    template<typename RowType>
    BCSV_ALWAYS_INLINE bool fast_string(RowType& row, size_t col, PyObject* o) {
        if (!PyUnicode_CheckExact(o)) return false;
        Py_ssize_t len = 0;
        const char* p = PyUnicode_AsUTF8AndSize(o, &len);
        if (!p) { PyErr_Clear(); return false; }                  // generic path raises
        if (static_cast<size_t>(len) > bcsv::MAX_STRING_LENGTH) return false;  // ditto
        const std::string_view sv(p, static_cast<size_t>(len));
        if (row.template get<std::string_view>(col) != sv)
            row.set(col, sv);
        return true;
    }

    template<typename RowType>
    BCSV_ALWAYS_INLINE bool try_set_fast(RowType& row, size_t col,
                                         bcsv::ColumnType ct, PyObject* o) {
        switch (ct) {
#define X(T, E)                                         \
            case E: {                                   \
                T v;                                    \
                if (!fast_scalar<T>(o, v)) return false;\
                row.set(col, v);                        \
                return true;                            \
            }
            BCSV_FOR_EACH_NUMERIC_TYPE(X)
#undef X
            case bcsv::ColumnType::STRING:
                return fast_string(row, col, o);
            default:
                return false;
        }
    }

    template<typename RowType>
    inline void set_column_value(RowType& row, size_t col,
                                 bcsv::ColumnType ct, const nb::object& value) {
        try {
            switch (ct) {
#define X(T, E)                                                                  \
    case E:                                                                      \
        if constexpr (std::is_integral_v<T>) {                                   \
            const std::optional<T> v = exact_scalar<T>(value);                   \
            if (!v) raise_not_storable(row.layout().columnName(col), ct, value); \
            row.set(col, *v);                                                    \
        } else {                                                                 \
            const double d = convert_float(value, ct);                           \
            const T      v = static_cast<T>(d);                                  \
            if (is_too_large(d, v))                                              \
                raise_not_storable(row.layout().columnName(col), ct, value);     \
            row.set(col, v);                                                     \
        }                                                                        \
        break;
                BCSV_FOR_EACH_NUMERIC_TYPE(X)
#undef X
                case bcsv::ColumnType::STRING: {
                    std::string s = nb::isinstance<nb::str>(value)
                                        ? nb::cast<std::string>(value)
                                        : nb::cast<std::string>(nb::str(value));
                    if (s.size() > bcsv::MAX_STRING_LENGTH)
                        throw std::runtime_error(
                            "String at column " + std::to_string(col) +
                            " exceeds maximum length (" + std::to_string(s.size()) +
                            " > " + std::to_string(bcsv::MAX_STRING_LENGTH) + ")");
                    row.set(col, std::move(s));
                    break;
                }
                default:
                    throw std::runtime_error("Unsupported column type");
            }
        } catch (const nb::cast_error& e) {
            throw std::runtime_error("Type conversion error for column " +
                                     std::to_string(col) + ": " + e.what());
        }
    }

#ifndef NB_LIST_GET_ITEM          // nanobind's borrowed list access (limited-API aware)
#  define NB_LIST_GET_ITEM PyList_GetItem
#endif

    /// Fill `row` from a Python list of exactly n values (length checked by
    /// the caller): fast path per value, generic set_column_value otherwise.
    template<typename RowType>
    inline void set_row_from_list(RowType& row, const bcsv::ColumnType* types,
                                  size_t n, const nb::list& values) {
#if defined(NB_FREE_THREADED)
        for (size_t i = 0; i < n; ++i)
            set_column_value(row, i, types[i], values[i]);
#else
        PyObject* lst = values.ptr();
        for (size_t i = 0; i < n; ++i) {
            PyObject* o = NB_LIST_GET_ITEM(lst, static_cast<Py_ssize_t>(i));
            if (try_set_fast(row, i, types[i], o)) [[likely]]
                continue;
            set_column_value(row, i, types[i], nb::borrow(o));
            // The generic path may run Python code (__index__, __float__,
            // __str__) that could resize the list under us.
            if (static_cast<size_t>(PyList_Size(lst)) != n)
                throw std::runtime_error("Row list was modified while it was being written");
        }
#endif
    }

    // ── Cached layout metadata for hot loops ───────────────────────────

    class OptimizedRowWriter {
        std::vector<bcsv::ColumnType> col_types_;
        size_t                        n_;

    public:
        explicit OptimizedRowWriter(const bcsv::Layout& layout)
            : n_(layout.columnCount()) {
            col_types_.reserve(n_);
            for (size_t i = 0; i < n_; ++i)
                col_types_.emplace_back(layout.columnType(i));
        }
        template<typename RowType>
        void write_row_fast(RowType& row, const nb::list& values) const {
            set_row_from_list(row, col_types_.data(), n_, values);
        }
    };

    // ── PyWriter: variant-based codec selection ────────────────────────

    struct PyWriter {
        using FlatWriter    = bcsv::WriterFlat<bcsv::Layout>;
        using ZoHWriter     = bcsv::WriterZoH<bcsv::Layout>;
        using DeltaWriter   = bcsv::WriterDelta<bcsv::Layout>;
        using DeltaSparseWriter = bcsv::WriterDeltaSparse<bcsv::Layout>;
        using WriterVariant = std::variant<FlatWriter, ZoHWriter, DeltaWriter, DeltaSparseWriter>;

        std::optional<WriterVariant>      writer_;
        std::optional<OptimizedRowWriter> cached_row_writer;
        std::string                       codec_name_;

        explicit PyWriter(const bcsv::Layout& layout, const std::string& row_codec = "delta")
            : codec_name_(row_codec) {
            if (row_codec == "flat")
                writer_.emplace(std::in_place_type<FlatWriter>, layout);
            else if (row_codec == "zoh")
                writer_.emplace(std::in_place_type<ZoHWriter>, layout);
            else if (row_codec == "delta")
                writer_.emplace(std::in_place_type<DeltaWriter>, layout);
            else if (row_codec == "delta_sparse")
                writer_.emplace(std::in_place_type<DeltaSparseWriter>, layout);
            else
                throw std::runtime_error("Unknown row codec: '" + row_codec +
                                         "'. Use 'delta', 'delta_sparse', 'zoh', or 'flat'.");
        }

        template<typename F>
        decltype(auto) visit(F&& f) {
            return std::visit(std::forward<F>(f), *writer_);
        }
        template<typename F>
        decltype(auto) visit(F&& f) const {
            return std::visit(std::forward<F>(f), *writer_);
        }

        OptimizedRowWriter& ensureCachedWriter() {
            if (!cached_row_writer.has_value())
                cached_row_writer.emplace(visit([](auto& w) -> const bcsv::Layout& { return w.layout(); }));
            return *cached_row_writer;
        }

        void invalidateCache() { cached_row_writer.reset(); }
    };

#ifdef BCSV_HAS_ASYNC_WRITER
    // ── PyAsyncWriter: Writer driven by a worker thread (ADR-0017, 1.6.1) ──
    // Same shape as PyWriter. AsyncWriter owns a thread, so it is neither
    // copyable nor movable: the variant is emplaced in place and never moved.
    struct PyAsyncWriter {
        using FlatWriter        = bcsv::AsyncWriter<bcsv::Layout, bcsv::RowCodecFlat001<bcsv::Layout>>;
        using ZoHWriter         = bcsv::AsyncWriter<bcsv::Layout, bcsv::RowCodecZoH001<bcsv::Layout>>;
        using DeltaWriter       = bcsv::AsyncWriter<bcsv::Layout, bcsv::RowCodecDelta002<bcsv::Layout>>;
        using DeltaSparseWriter = bcsv::AsyncWriter<bcsv::Layout, bcsv::RowCodecDelta003<bcsv::Layout>>;
        using WriterVariant     = std::variant<FlatWriter, ZoHWriter, DeltaWriter, DeltaSparseWriter>;

        std::optional<WriterVariant>      writer_;
        std::optional<OptimizedRowWriter> cached_row_writer;
        std::string                       codec_name_;

        PyAsyncWriter(const bcsv::Layout& layout, const std::string& row_codec, size_t queue_rows)
            : codec_name_(row_codec) {
            if (row_codec == "flat")
                writer_.emplace(std::in_place_type<FlatWriter>, layout, queue_rows);
            else if (row_codec == "zoh")
                writer_.emplace(std::in_place_type<ZoHWriter>, layout, queue_rows);
            else if (row_codec == "delta")
                writer_.emplace(std::in_place_type<DeltaWriter>, layout, queue_rows);
            else if (row_codec == "delta_sparse")
                writer_.emplace(std::in_place_type<DeltaSparseWriter>, layout, queue_rows);
            else
                throw std::runtime_error("Unknown row codec: '" + row_codec +
                                         "'. Use 'delta', 'delta_sparse', 'zoh', or 'flat'.");
        }
        ~PyAsyncWriter() {
            // The worker may still be compressing: never join with the GIL held.
            nb::gil_scoped_release release;
            writer_.reset();
        }

        template<typename F>
        decltype(auto) visit(F&& f) { return std::visit(std::forward<F>(f), *writer_); }
        template<typename F>
        decltype(auto) visit(F&& f) const { return std::visit(std::forward<F>(f), *writer_); }

        OptimizedRowWriter& ensureCachedWriter() {
            if (!cached_row_writer.has_value())
                cached_row_writer.emplace(visit([](auto& w) -> const bcsv::Layout& { return w.layout(); }));
            return *cached_row_writer;
        }

        /// Convert with the GIL held (Python objects), then hand the row over.
        /// The fast path does not release the GIL: a free ring slot means the
        /// hand-off is a row copy, cheaper than a GIL round trip. Only a full
        /// ring (back-pressure) releases it while blocking.
        void writeOne(const nb::list& values) {
            auto& cached = ensureCachedWriter();
            visit([&](auto& w) {
                cached.write_row_fast(w.row(), values);
                if (!w.tryWriteRow()) {
                    nb::gil_scoped_release release;
                    w.writeRow();
                }
            });
        }
    };
#endif

    // ── Numpy columnar I/O helpers ─────────────────────────────────────

    inline nb::object bcsv_type_to_numpy_dtype(bcsv::ColumnType ct) {
        auto np = nb::module_::import_("numpy");
        switch (ct) {
            case bcsv::ColumnType::BOOL: return np.attr("dtype")("bool");
            case bcsv::ColumnType::INT8: return np.attr("dtype")("int8");
            case bcsv::ColumnType::INT16: return np.attr("dtype")("int16");
            case bcsv::ColumnType::INT32: return np.attr("dtype")("int32");
            case bcsv::ColumnType::INT64: return np.attr("dtype")("int64");
            case bcsv::ColumnType::UINT8: return np.attr("dtype")("uint8");
            case bcsv::ColumnType::UINT16: return np.attr("dtype")("uint16");
            case bcsv::ColumnType::UINT32: return np.attr("dtype")("uint32");
            case bcsv::ColumnType::UINT64: return np.attr("dtype")("uint64");
            case bcsv::ColumnType::FLOAT: return np.attr("dtype")("float32");
            case bcsv::ColumnType::DOUBLE: return np.attr("dtype")("float64");
            case bcsv::ColumnType::FLOAT16: return np.attr("dtype")("float16");
            case bcsv::ColumnType::FLOAT8_E4M3:
            case bcsv::ColumnType::FLOAT8_E5M2: return np.attr("dtype")("float32");
            default: return np.attr("dtype")("object");
        }
    }

    /// True if `stored`, which numpy made from `o`, is the value of `o`. Knows
    /// the inputs numpy takes and write_row() does not (numpy.bool_, Decimal...).
    template<typename T>
    bool is_same_value(const nb::object& o, T stored) {
        if (const std::optional<T> v = exact_scalar<T>(o)) return *v == stored;
        if (nb::hasattr(o, "dtype")) {                 // datetime64: its int64 count
            const std::string kind = nb::cast<std::string>(o.attr("dtype").attr("kind"));
            if (kind == "M" || kind == "m")
                return exact_scalar<T>(o.attr("astype")("int64").attr("item")()) == stored;
        }
        nb::object s = nb::cast(stored);
        int eq = PyObject_RichCompareBool(o.ptr(), s.ptr(), Py_EQ);
        // An object that is only convertible to int (an IPv4Address, bytes) is
        // compared by that int. One that has __float__ was truncated.
        if (eq == 0 && !nb::hasattr(o, "__float__")) {
            nb::object i = nb::steal(PyNumber_Long(o.ptr()));
            eq = i.is_valid() ? PyObject_RichCompareBool(i.ptr(), s.ptr(), Py_EQ) : 0;
        }
        PyErr_Clear();
        return eq == 1;
    }

    /// Raises for the first element of `src` (1-D array, list or tuple) that T
    /// cannot hold, or, given `stored`, that numpy changed.
    template<typename T>
    void check_elements(const nb::object& src, const T* stored, size_t n,
                        bcsv::ColumnType ct, const std::string& name) {
        constexpr size_t CHUNK = 65536;   // bounds the temporary list
        for (size_t start = 0; start < n; start += CHUNK) {
            const size_t len = std::min(CHUNK, n - start);
            nb::object part = nb::steal(PySequence_GetSlice(
                src.ptr(), static_cast<Py_ssize_t>(start), static_cast<Py_ssize_t>(start + len)));
            if (!part.is_valid()) throw nb::python_error();
            if (nb::hasattr(part, "tolist")) part = part.attr("tolist")();
            const nb::list items(part);
            if (items.size() != len)
                throw std::runtime_error("Column '" + name + "' was modified while it was being written");
            for (size_t i = 0; i < len; ++i) {
                PyObject* o = NB_LIST_GET_ITEM(items.ptr(), static_cast<Py_ssize_t>(i));
                T v;
                if (stored && fast_scalar<T>(o, v) && v == stored[start + i]) [[likely]]
                    continue;
                const nb::object item = nb::borrow(o);
                if (!(stored ? is_same_value<T>(item, stored[start + i])
                             : exact_scalar<T>(item).has_value()))
                    raise_not_storable(name, ct, item, start + i);
            }
        }
    }

    /// A list of plain ints in range (or of True/False) as a numpy array, without
    /// numpy's slower conversion; nothing if any element is something else.
    template<typename T>
    nb::object exact_list_to_array(const nb::object& np, const nb::object& list, const nb::object& dtype) {
        const Py_ssize_t n = PyList_Size(list.ptr());
        nb::object arr = np.attr("empty")(n, "dtype"_a = dtype);
        T* out = reinterpret_cast<T*>(nb::cast<intptr_t>(arr.attr("ctypes").attr("data")));
        for (Py_ssize_t i = 0; i < n; ++i)
            if (!fast_scalar<T>(NB_LIST_GET_ITEM(list.ptr(), i), out[i])) return nb::object();
        return arr;
    }

    template<typename T>
    nb::object to_exact_array(const nb::object& np, const nb::object& data, const nb::object& dtype,
                              bcsv::ColumnType ct, const std::string& name) {
        nb::object src = data;
        // pandas dates with a time zone and periods: numpy would get objects.
        nb::object values = nb::getattr(data, "array", data);
        if (nb::hasattr(values, "asi8")) src = values.attr("asi8");
        const bool is_array = nb::hasattr(src, "__array__");
        if (is_array) {
            src = np.attr("asarray")(src);
            nb::object src_dtype = src.attr("dtype");
            if (src_dtype.is(dtype))
                return np.attr("ascontiguousarray")(src);
            char kind = nb::cast<std::string>(src_dtype.attr("kind")).at(0);
            if (kind == 'M' || kind == 'm') {          // datetime64: its int64 count
                src = src.attr("astype")("int64");
                kind = 'i';
            } else if (kind == 'c' && !nb::cast<bool>(np.attr("any")(src.attr("imag")).attr("item")())) {
                src = src.attr("real");
                kind = 'f';
            }
            // Where long double is double (MSVC, Apple ARM64), numpy.longdouble
            // items are not Python floats: read them as float64, which is exact.
            if (kind == 'f' && nb::cast<size_t>(src.attr("itemsize")) == 8)
                src = np.attr("asarray")(src, "dtype"_a = "float64");
            if (kind == 'b')
                return np.attr("ascontiguousarray")(src, "dtype"_a = dtype);
            if ((kind == 'i' || kind == 'u' || kind == 'f') &&
                nb::cast<size_t>(src.attr("itemsize")) <= 8) {      // not longdouble
                const size_t n = nb::cast<size_t>(src.attr("size"));
                if (n != 0 &&
                    (!exact_scalar<T>(src.attr("min")().attr("item")()) ||
                     !exact_scalar<T>(src.attr("max")().attr("item")()) ||
                     (kind == 'f' && !nb::cast<bool>(np.attr("array_equal")(src, np.attr("trunc")(src))))))
                    check_elements<T>(src.attr("ravel")(), nullptr, n, ct, name);
                return np.attr("ascontiguousarray")(src, "dtype"_a = dtype);
            }
        }
        nb::object arr;
        if (PyList_Check(src.ptr()))
            arr = exact_list_to_array<T>(np, src, dtype);
        else if (is_array && nb::cast<size_t>(src.attr("ndim")) == 1)
            arr = exact_list_to_array<T>(np, src.attr("tolist")(), dtype);
        if (arr.is_valid()) return arr;

        // Other objects and strings: numpy converts, then each element is compared.
        try {
            arr = np.attr("ascontiguousarray")(src, "dtype"_a = dtype);
        } catch (nb::python_error& e) {
            e.value().attr("add_note")("while converting " + column_label(name, ct));
            throw;
        }
        if (is_array || nb::cast<size_t>(arr.attr("ndim")) != 1 ||
            !(nb::isinstance<nb::list>(src) || nb::isinstance<nb::tuple>(src)))
            src = np.attr("asarray")(src, "dtype"_a = "object").attr("ravel")();
        check_elements<T>(src, reinterpret_cast<const T*>(nb::cast<intptr_t>(arr.attr("ctypes").attr("data"))),
                          nb::cast<size_t>(arr.attr("size")), ct, name);
        return arr;
    }

    /// FLOAT, DOUBLE and FLOAT16: as numpy converts, but a finite value must stay finite.
    template<typename T>
    nb::object to_float_array(const nb::object& np, const nb::object& data, const nb::object& dtype,
                              bcsv::ColumnType ct, const std::string& name) {
        nb::object arr = np.attr("ascontiguousarray")(data, "dtype"_a = dtype);
        if (nb::hasattr(data, "dtype") && data.attr("dtype").is(dtype)) return arr;
        const T*     p = reinterpret_cast<const T*>(nb::cast<intptr_t>(arr.attr("ctypes").attr("data")));
        const size_t n = nb::cast<size_t>(arr.attr("size"));
        const auto is_inf = [](T v) { return std::isinf(static_cast<double>(v)); };
        size_t i = static_cast<size_t>(std::find_if(p, p + n, is_inf) - p);
        if (i == n) return arr;

        // Some are infinite: raise unless they were before.
        nb::object src = nb::hasattr(data, "__array__") ? np.attr("asarray")(data)
                                                        : np.attr("asarray")(data, "dtype"_a = "object");
        src = src.attr("ravel")();
        const std::string kind = nb::cast<std::string>(src.attr("dtype").attr("kind"));
        if (kind == "f") {
            nb::object lost = np.attr("greater")(np.attr("isinf")(arr.attr("ravel")()), np.attr("isinf")(src));
            if (!nb::cast<bool>(lost.attr("any")().attr("item")())) return arr;
            i = nb::cast<size_t>(lost.attr("argmax")().attr("item")());
            raise_not_storable(name, ct, src[nb::int_(i)].attr("item")(), i);
        }
        for (; i < n; ++i) {
            if (!is_inf(p[i])) continue;
            const nb::object v = src[nb::int_(i)];
            bool was_inf;
            if (nb::isinstance<nb::str>(v) || nb::isinstance<nb::bytes>(v)) {
                // "inf", "-Infinity"; not "1e999"
                was_inf = nb::cast<bool>(nb::str(v).attr("lower")().attr("__contains__")("inf"));
            } else {
                was_inf = PyObject_RichCompareBool(v.ptr(), nb::float_(static_cast<double>(p[i])).ptr(), Py_EQ) == 1;
                PyErr_Clear();
            }
            if (!was_inf) raise_not_storable(name, ct, v, i);
        }
        return arr;
    }

    /// FLOAT8 columns, which numpy cannot hold: an array of the raw bits, one byte per value.
    template<typename T>
    nb::object to_float8_array(const nb::object& np, const nb::object& data,
                               bcsv::ColumnType ct, const std::string& name) {
        const nb::object wide = to_float_array<double>(np, data, np.attr("dtype")("float64"), ct, name);
        const size_t     n    = nb::cast<size_t>(wide.attr("size"));
        nb::object       bits = np.attr("empty")(n, "dtype"_a = "uint8");
        const double* src = reinterpret_cast<const double*>(nb::cast<intptr_t>(wide.attr("ctypes").attr("data")));
        T*            dst = reinterpret_cast<T*>(nb::cast<intptr_t>(bits.attr("ctypes").attr("data")));
        for (size_t i = 0; i < n; ++i) {
            dst[i] = static_cast<T>(src[i]);
            if (is_too_large(src[i], dst[i])) raise_not_storable(name, ct, nb::float_(src[i]), i);
        }
        return bits;
    }

    /// Column data as a contiguous numpy array of the column's type. numpy
    /// wraps, truncates and turns NaN into a number without an error; this
    /// raises instead of storing another value.
    nb::object to_column_array(const nb::object& np, const nb::object& data,
                               bcsv::ColumnType ct, const std::string& name) {
        const nb::object dtype = bcsv_type_to_numpy_dtype(ct);
        switch (ct) {
#define X(T, E)                                                         \
            case E:                                                     \
                if constexpr (std::is_integral_v<T>)                    \
                    return to_exact_array<T>(np, data, dtype, ct, name);\
                else if constexpr (!std::is_same_v<BufferItem<T>, T>)   \
                    return to_float8_array<T>(np, data, ct, name);      \
                else                                                    \
                    return to_float_array<T>(np, data, dtype, ct, name);
            BCSV_FOR_EACH_NUMERIC_TYPE(X)
#undef X
            default: throw std::runtime_error("Unsupported column type");
        }
    }

    /// The same for a pyarrow Array or ChunkedArray. to_numpy() turns nulls into
    /// NaN or None, so they are refused here, where they can still be named.
    nb::object arrow_to_column_array(const nb::object& np, const nb::object& col,
                                     bcsv::ColumnType ct, const std::string& name) {
        const int64_t nulls = is_exact_type(ct) ? nb::cast<int64_t>(col.attr("null_count")) : 0;
        if (nulls != 0)
            throw std::runtime_error(column_label(name, ct) + " contains " + std::to_string(nulls) +
                                     " null value(s), which BCSV cannot store. Fill or drop them "
                                     "before writing.");
        return to_column_array(np, col.attr("to_numpy")("zero_copy_only"_a = false), ct, name);
    }

    /// Allocates the per-column numpy result arrays of the read loops.
    /// Looking up numpy.empty and building a dtype for every column, then
    /// reading the data pointer through ndarray.ctypes, cost ~1 us per column
    /// - per call, which dominated small read_batch() calls on wide files.
    /// Here the dtype objects are built once per type and the pointer comes
    /// from the buffer protocol. The arrays are the same np.empty() arrays.
    class NumpyColumnAllocator {
        nb::object                  empty_;
        std::array<nb::object, COLUMN_TYPES> dtypes_{};

    public:
        NumpyColumnAllocator() : empty_(nb::module_::import_("numpy").attr("empty")) {}

        nb::object alloc(bcsv::ColumnType ct, size_t n, void*& data) {
            nb::object& dt = dtypes_.at(static_cast<size_t>(ct));
            if (!dt.is_valid())
                dt = bcsv_type_to_numpy_dtype(ct);
            nb::object arr = empty_(nb::make_tuple(static_cast<int64_t>(n)), "dtype"_a = dt);
            Py_buffer view;
            if (PyObject_GetBuffer(arr.ptr(), &view, PyBUF_WRITABLE | PyBUF_C_CONTIGUOUS) != 0)
                throw nb::python_error();
            data = view.buf;
            PyBuffer_Release(&view);   // arr keeps the memory alive
            return arr;
        }
    };

    // ── Type-grouped columnar fill ────────────────────────────────────
    //
    // Transposing a row-wise file into column-major buffers used to run
    // a per-cell helper that switched over ColumnType for every single
    // value.  On a wide file that is the dominant cost -- a 950-column,
    // 139k-row recording is 132 M switch dispatches, and because the types are
    // interleaved within each row the indirect branch mispredicts constantly.
    //
    // ColumnFillPlan hoists the dispatch out of the row loop: columns are
    // bucketed by type once per batch, then each bucket is drained by a loop
    // with a compile-time T, so the per-cell work is a typed load and a typed
    // store with a fully predictable branch.  This mirrors what the row codecs
    // already do with forEachScalarType (see row_codec_delta002.hpp).
    struct ColumnFillPlan {
        struct Entry {
            size_t src;   ///< column index in the source row
            void*  dst;   ///< base of that column's output buffer
        };
        /// Indexed by static_cast<size_t>(ColumnType); STRING is left empty and
        /// handled by the caller, which owns the string storage.
        std::array<std::vector<Entry>, COLUMN_TYPES> by_type{};

        void add(bcsv::ColumnType ct, size_t src, void* dst) {
            by_type[static_cast<size_t>(ct)].push_back(Entry{src, dst});
        }
    };

    template<typename RowType>
    BCSV_ALWAYS_INLINE void fill_row_grouped(const ColumnFillPlan& plan,
                                             const RowType& row, size_t row_idx) {
#define X(T, E)                                                              \
        for (const auto& e : plan.by_type[static_cast<size_t>(E)])           \
            static_cast<BufferItem<T>*>(e.dst)[row_idx] = static_cast<BufferItem<T>>(row.template get<T>(e.src));
        BCSV_FOR_EACH_NUMERIC_TYPE(X)
#undef X
    }

    /// Write-direction mirror of ColumnFillPlan: same reasoning, same shape.
    struct ColumnStorePlan {
        struct Entry {
            size_t      dst;   ///< column index in the destination row
            const void* src;   ///< base of that column's input buffer
        };
        std::array<std::vector<Entry>, COLUMN_TYPES> by_type{};

        void add(bcsv::ColumnType ct, size_t dst, const void* src) {
            by_type[static_cast<size_t>(ct)].push_back(Entry{dst, src});
        }
    };

    template<typename RowType>
    BCSV_ALWAYS_INLINE void store_row_grouped(const ColumnStorePlan& plan,
                                              RowType& row, size_t row_idx) {
#define X(T, E)                                                              \
        for (const auto& e : plan.by_type[static_cast<size_t>(E)])           \
            row.set(e.dst, static_cast<const T*>(e.src)[row_idx]);
        BCSV_FOR_EACH_NUMERIC_TYPE(X)
#undef X
    }

    // ── Metadata ⇄ dict ────────────────────────────────────────────────

    using DaReader = bcsv::ReaderDirectAccess<bcsv::Layout>;

    std::string to_utf8(nb::handle text) {
        Py_ssize_t  size = 0;
        const char* data = PyUnicode_AsUTF8AndSize(text.ptr(), &size);
        if (!data) throw nb::python_error();                       // lone surrogates
        return std::string(data, static_cast<size_t>(size));
    }

    /// One value of a metadata dict. What would read back as another value raises.
    bcsv::MetadataValue to_metadata_value(const std::string& key, nb::object value) {
        // A numpy number or bool stands for the Python one; a datetime64 does not.
        if (nb::hasattr(value, "dtype") && nb::hasattr(value, "item") && nb::cast<size_t>(value.attr("ndim")) == 0 &&
            nb::cast<std::string>(value.attr("dtype").attr("kind")).find_first_of("biuf") == 0)
            value = value.attr("item")();

        PyObject* o = value.ptr();
        if (value.is_none()) return std::monostate{};
        if (PyBool_Check(o)) return o == Py_True;
        if (PyLong_Check(o)) {
            // The one registered UINT64 attribute; a Python int does not say which it is.
            const bool unsigned_key = key.starts_with("bcsv.col.") && key.ends_with(".nulls_filled");
            int overflow = 0;
            const long long v = PyLong_AsLongLongAndOverflow(o, &overflow);
            if (overflow == 0 && !(unsigned_key && v >= 0)) return static_cast<int64_t>(v);
            const unsigned long long u = PyLong_AsUnsignedLongLong(o);
            if (PyErr_Occurred()) {
                PyErr_Clear();
                throw nb::value_error(("Metadata '" + key + "': the integer is out of range").c_str());
            }
            return static_cast<uint64_t>(u);
        }
        if (PyFloat_Check(o)) return PyFloat_AsDouble(o);
        if (PyUnicode_Check(o)) return to_utf8(value);
        if (PyBytes_Check(o)) {
            const auto* data = reinterpret_cast<const std::byte*>(PyBytes_AsString(o));
            return std::vector<std::byte>(data, data + PyBytes_Size(o));
        }
        if (PyDict_Check(o) || PyList_Check(o)) {
            const nb::object json = nb::module_::import_("json");
            const nb::object text = json.attr("dumps")(value, "ensure_ascii"_a = false, "allow_nan"_a = false,
                                                       "separators"_a = nb::make_tuple(",", ":"));
            if (!json.attr("loads")(text).equal(value))        // {1: 2} would come back as {"1": 2}
                throw nb::value_error(("Metadata '" + key + "': JSON cannot hold this value unchanged "
                                       "(keys must be str, sequences lists)").c_str());
            return bcsv::Json{to_utf8(text)};
        }
        throw nb::type_error(("Metadata '" + key + "': a value must be None, bool, int, float, str, "
                              "bytes, dict or list").c_str());
    }

    nb::object from_metadata_value(const std::string& key, const bcsv::MetadataValue& value) {
        return std::visit([&](const auto& v) -> nb::object {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::monostate>) {
                return nb::none();
            } else if constexpr (std::is_same_v<T, bcsv::Json>) {
                try {
                    return nb::module_::import_("json").attr("loads")(nb::cast(v.text));
                } catch (nb::python_error& e) {                 // the library does not check the text
                    e.value().attr("add_note")("in metadata '" + key + "'");
                    throw;
                }
            } else if constexpr (std::is_same_v<T, std::vector<std::byte>>) {
                return nb::bytes(reinterpret_cast<const char*>(v.data()), v.size());
            } else {
                return nb::cast(v);
            }
        }, value);
    }

    nb::dict metadata_to_dict(const bcsv::Metadata& metadata) {
        nb::dict result;
        for (const auto& [key, value] : metadata)
            result[nb::cast(key)] = from_metadata_value(key, value);
        return result;
    }

    using MetadataPairs = std::vector<bcsv::Metadata::Entry>;

    void add_pairs(MetadataPairs& pairs, const nb::dict& dict) {
        for (nb::handle item : dict.items()) {
            const nb::object key = item[0];
            if (!PyUnicode_Check(key.ptr())) throw nb::type_error("Metadata keys must be str");
            std::string name = to_utf8(key);
            bcsv::MetadataValue value = to_metadata_value(name, item[1]);
            pairs.emplace_back(std::move(name), std::move(value));
        }
    }

    /// Sets the pairs in key order, in which Metadata is filled in linear time.
    void set_pairs(bcsv::Metadata& metadata, MetadataPairs pairs) {
        std::ranges::sort(pairs, {}, &bcsv::Metadata::Entry::first);
        const auto twice = std::ranges::adjacent_find(pairs, {}, &bcsv::Metadata::Entry::first);
        if (twice != pairs.end())
            throw nb::value_error(("Metadata '" + twice->first + "' is given twice").c_str());
        for (auto& [key, value] : pairs)
            metadata.set(std::move(key), std::move(value));
    }

    bcsv::Metadata to_metadata(const std::optional<nb::dict>& dict) {
        bcsv::Metadata metadata;
        if (dict) {
            MetadataPairs pairs;
            add_pairs(pairs, *dict);
            set_pairs(metadata, std::move(pairs));
        }
        return metadata;
    }

    /// The index of a column given by name or index.
    size_t column_ref(const bcsv::Layout& layout, nb::handle ref) {
        if (PyUnicode_Check(ref.ptr())) {
            const std::string name = to_utf8(ref);
            if (!layout.hasColumn(name)) throw nb::value_error(("No column '" + name + "'").c_str());
            return layout.columnIndex(name);
        }
        size_t index = 0;
        if (PyBool_Check(ref.ptr()) || !nb::try_cast(ref, index) || index >= layout.columnCount())
            throw nb::value_error("A column is given by its name or by its index, counted from 0");
        return index;
    }

    /// The header metadata of Writer.open(): that of metadata_from, then the given pairs on top.
    bcsv::Metadata header_metadata_for(const bcsv::Layout& layout,
                                       const std::optional<nb::dict>& metadata,
                                       const std::optional<nb::dict>& column_metadata,
                                       const nb::object& metadata_from,
                                       const std::optional<nb::list>& metadata_columns) {
        bcsv::Metadata result;
        if (!metadata_from.is_none()) {
            const bcsv::Reader<bcsv::Layout>* source = nullptr;
            if (nb::isinstance<DaReader>(metadata_from))
                source = &nb::cast<const DaReader&>(metadata_from);
            else if (!nb::try_cast(metadata_from, source))
                throw nb::type_error("metadata_from must be a Reader or ReaderDirectAccess");
            if (!source->isOpen()) throw nb::value_error("metadata_from: the reader is not open");
            result = source->headerMetadata();             // as a whole: keeps unknown bcsv.* keys
            if (metadata_columns) {
                if (metadata_columns->size() != layout.columnCount())
                    throw nb::value_error("metadata_columns needs one source column, or None, for each column of the writer");
                std::vector<size_t> sources;
                for (nb::handle ref : *metadata_columns)
                    sources.push_back(ref.is_none() ? SIZE_MAX : column_ref(source->layout(), ref));
                result = result.selectColumns(sources);
            }
        } else if (metadata_columns) {
            throw nb::value_error("metadata_columns needs metadata_from");
        }

        MetadataPairs pairs;
        if (metadata) add_pairs(pairs, *metadata);
        if (column_metadata) {
            for (nb::handle item : column_metadata->items()) {
                const size_t column = column_ref(layout, item[0]);
                const nb::object attributes = item[1];
                if (!nb::isinstance<nb::dict>(attributes))
                    throw nb::type_error("column_metadata: the attributes of a column are a dict");
                for (nb::handle attribute : nb::borrow<nb::dict>(attributes).items()) {
                    const nb::object name = attribute[0];
                    if (!PyUnicode_Check(name.ptr())) throw nb::type_error("Metadata keys must be str");
                    std::string key = bcsv::detail::columnKey(column, to_utf8(name));
                    bcsv::MetadataValue value = to_metadata_value(key, attribute[1]);
                    pairs.emplace_back(std::move(key), std::move(value));
                }
            }
        }
        set_pairs(result, std::move(pairs));
        return result;
    }

    /// has_footer() and the metadata methods of both readers.
    template<typename ReaderT, typename PyClassT>
    void bind_file_metadata(PyClassT& cls) {
        cls
            .def("has_footer", [](ReaderT& r) { return r.hasFooter(); })
            .def("metadata", [](ReaderT& r) { return metadata_to_dict(r.metadata()); })
            .def("header_metadata", [](ReaderT& r) { return metadata_to_dict(r.headerMetadata()); })
            .def("footer_metadata", [](ReaderT& r) { return metadata_to_dict(r.footerMetadata()); })
            .def("column_metadata", [](ReaderT& r) {
                const bcsv::Layout& layout = r.layout();
                nb::dict result;
                for (const bcsv::Metadata* metadata : {&r.headerMetadata(), &r.footerMetadata()}) {
                    for (const auto& [key, value] : *metadata) {
                        const auto column = bcsv::detail::parseColumnKey(key);
                        if (!column || column->column >= layout.columnCount()) continue;
                        nb::object attributes = result.attr("setdefault")(layout.columnName(column->column), nb::dict());
                        attributes[nb::cast(std::string(column->attribute))] = from_metadata_value(key, value);
                    }
                }
                return result;
            });
    }

    // ── Shared columnar write loop ────────────────────────────────────
    // Used by both write_columns and write_from_arrow.

    inline void write_columnar_core(
        const bcsv::Layout& layout,
        const std::string&  row_codec,
        const std::string&  filename,
        size_t num_rows, size_t num_cols,
        const std::vector<const void*>&              bufs,
        const std::vector<std::vector<std::string>>& string_cols,
        const std::vector<bool>&                     is_string,
        const std::vector<bcsv::ColumnType>&         col_types,
        size_t                                       compression_level,
        bcsv::FileFlags                              flags,
        bcsv::Metadata                               metadata,
        std::optional<uint64_t>                      creation_time) {
        PyWriter pw(layout, row_codec);
        pw.visit([&](auto& w) {
            nb::gil_scoped_release release;
            w.setMetadata(std::move(metadata));      // refused before the file is touched
            if (creation_time) w.setCreationTime(*creation_time);
            if (!w.open(filename, true, compression_level, bcsv::DEFAULT_PACKET_SIZE_KB, flags))
                throw std::runtime_error("Failed to open file for writing: " + filename);
            ColumnStorePlan plan;
            std::vector<size_t> str_cols;
            for (size_t c = 0; c < num_cols; ++c) {
                if (is_string[c]) str_cols.push_back(c);
                else              plan.add(col_types[c], c, bufs[c]);
            }
            for (size_t r = 0; r < num_rows; ++r) {
                auto& row = w.row();
                store_row_grouped(plan, row, r);
                for (size_t c : str_cols)
                    row.set(c, string_cols[c][r]);
                w.writeRow();
            }
            w.close();
        });
    }

    // ── Reads that would return a value no row holds ──────────────────

    /// The row buffer of a reader (or sampler) that has read nothing yet, or is
    /// closed, holds zeros and empty strings. They are not data.
    void require_current_row(size_t row_pos) {
        if (row_pos == 0)
            throw std::runtime_error("No current row: read one first (the reader has not "
                                     "read any row, or is closed)");
    }

    /// To call when a read returned false: at the end of the data a reader has no
    /// error message. If it has one, rows are missing. "Warning:" is no error.
    template<typename ReaderT>
    void require_clean_end(const ReaderT& r) {
        const std::string& msg = r.getErrorMsg();
        if (!msg.empty() && !msg.starts_with("Warning:")) throw std::runtime_error(msg);
    }

    /// readNext(), where false means the end of the data and nothing else. For a
    /// Reader it may run without the GIL. A CsvReader reads a cell that is not a
    /// value of its column's type as 0 or False, skips a line with the wrong number
    /// of cells, and only notes it in error_msg(): warn, once per file.
    template<typename ReaderT>
    bool next_row(ReaderT& r) {
        bool ok;
        if constexpr (requires { r.parseErrorCount(); }) {
            const size_t errors = r.parseErrorCount();
            ok = r.readNext();
            if (errors == 0 && r.parseErrorCount() != 0) {
                const std::string msg = r.getErrorMsg() + ". Such cells are read as 0 or False, such lines "
                                        "are skipped; this warning is given once per file.";
                if (PyErr_WarnEx(PyExc_UserWarning, msg.c_str(), 1) != 0) throw nb::python_error();
            }
        } else {
            ok = r.readNext();
        }
        if (!ok) require_clean_end(r);
        return ok;
    }

    /// open() of a reader, which throws why it failed, and for which file. To call with the GIL held.
    template<typename ReaderT, typename... Args>
    void open_reader(ReaderT& r, const std::string& filename, Args... args) {
        bool success;
        { nb::gil_scoped_release release; success = r.open(filename, args...); }
        if (success) return;
        const std::string reason = r.getErrorMsg();
        throw std::runtime_error((reason.empty() ? "Failed to open file" : reason) + " (file: " + filename + ")");
    }

    /// The Sampler of the Python API: knows its reader, so that next() can tell
    /// the end of the data from a reader that cannot go on.
    struct PySampler : bcsv::Sampler<bcsv::Layout> {
        const bcsv::Reader<bcsv::Layout>* source;

        explicit PySampler(bcsv::Reader<bcsv::Layout>& reader)
            : bcsv::Sampler<bcsv::Layout>(reader), source(&reader) {}

        bool next_row() {
            const bool ok = next();
            if (!ok) require_clean_end(*source);
            return ok;
        }
    };

    // ── Shared binding helpers for reader-like / writer-like classes ───
    // Attaches read_row, read_all, __enter__, __exit__, __iter__, __next__
    // to any class that has .readNext(), .row(), .layout(), .close().

    template<typename ReaderT, typename PyClassT>
    void bind_reader_iteration(PyClassT& cls) {
        cls
            .def("read_row", [](ReaderT& r) -> nb::object {
                if (!next_row(r))
                    return nb::none();
                return row_to_list(r.row(), r.layout());
            })
            .def("read_all", [](ReaderT& r) -> nb::list {
                nb::list     result;
                const auto&  layout = r.layout();
                const size_t n      = layout.columnCount();
                // Cache column types to avoid per-row layout lookups
                std::vector<bcsv::ColumnType> col_types(n);
                for (size_t i = 0; i < n; ++i)
                    col_types[i] = layout.columnType(i);
                while (next_row(r)) {
                    const auto& row = r.row();
                    nb::list    row_list;
                    for (size_t i = 0; i < n; ++i)
                        row_list.append(extract_column_value(row, i, col_types[i]));
                    result.append(std::move(row_list));
                }
                return result;
            })
            .def("__enter__", [](ReaderT& r) -> ReaderT& { return r; }, nb::rv_policy::reference)
            .def("__exit__", [](ReaderT& r, nb::args) { r.close(); })
            .def("__iter__", [](ReaderT& r) -> ReaderT& { return r; }, nb::rv_policy::reference)
            .def("__next__", [](ReaderT& r) -> nb::object {
            if (!next_row(r)) throw nb::stop_iteration();
            return row_to_list(r.row(), r.layout()); });
    }

    // Attaches write_row, write_rows to any class that has .row(), .layout(), .writeRow().
    template<typename WriterT, typename PyClassT>
    void bind_writer_rows(PyClassT& cls) {
        cls
            .def("write_row", [](WriterT& w, const nb::list& values) {
                auto&       row    = w.row();
                const auto& layout = row.layout();
                if (values.size() != layout.columnCount())
                    throw std::runtime_error("Row length mismatch: expected " +
                                             std::to_string(layout.columnCount()) + ", got " + std::to_string(values.size()));
                set_row_from_list(row, layout.columnTypes().data(), values.size(), values);
                return w.writeRow();
            })
            .def("write_rows", [](WriterT& w, const nb::list& rows) {
            const auto& layout = w.layout();
            const size_t expected = layout.columnCount();
            for (size_t i = 0; i < rows.size(); ++i) {
                nb::list vals = nb::cast<nb::list>(rows[i]);
                if (vals.size() != expected)
                    throw std::runtime_error("Row " + std::to_string(i) + " length mismatch: expected " +
                        std::to_string(expected) + ", got " + std::to_string(vals.size()));
                auto& row = w.row();
                set_row_from_list(row, layout.columnTypes().data(), expected, vals);
                w.writeRow();
            } }, "Write multiple rows efficiently");
    }

    // ── Arrow C Data Interface helpers ─────────────────────────────────

    // Returns Arrow format string for a BCSV column type
    const char* bcsv_type_to_arrow_format(bcsv::ColumnType ct) {
        switch (ct) {
            case bcsv::ColumnType::BOOL: return "b";
            case bcsv::ColumnType::INT8: return "c";
            case bcsv::ColumnType::INT16: return "s";
            case bcsv::ColumnType::INT32: return "i";
            case bcsv::ColumnType::INT64: return "l";
            case bcsv::ColumnType::UINT8: return "C";
            case bcsv::ColumnType::UINT16: return "S";
            case bcsv::ColumnType::UINT32: return "I";
            case bcsv::ColumnType::UINT64: return "L";
            case bcsv::ColumnType::FLOAT: return "f";
            case bcsv::ColumnType::DOUBLE: return "g";
            case bcsv::ColumnType::STRING: return "u"; // utf-8
            case bcsv::ColumnType::FLOAT16: return "e";
            case bcsv::ColumnType::FLOAT8_E4M3:
            case bcsv::ColumnType::FLOAT8_E5M2: return "f";
            default: throw std::runtime_error("Unsupported column type for Arrow");
        }
    }

    /// Bytes per value in numpy and Arrow buffers; a bool is one byte before it is packed.
    size_t buffer_item_size(bcsv::ColumnType ct) {
        return bcsv::visitColumnType(ct, []<typename T>() { return sizeof(BufferItem<T>); });
    }

    // Private data for release callbacks — owns allocated memory
    struct ArrowColumnData {
        std::vector<uint8_t>     data_buf;            // numeric data or bool bit-packed
        std::vector<int32_t>     offsets_buf;         // string offsets
        std::vector<char>        string_data_buf;     // concatenated string bytes
        std::vector<const void*> buffer_ptrs;         // buffer pointer array for ArrowArray
        char*                    name_copy = nullptr; // schema name (heap-allocated copy)

        ~ArrowColumnData() {
            delete[] name_copy;
        }
    };

    void release_arrow_schema(ArrowSchema* schema) {
        if (!schema->release)
            return;
        // Free children schemas
        if (schema->children) {
            for (int64_t i = 0; i < schema->n_children; ++i) {
                if (schema->children[i] && schema->children[i]->release) {
                    schema->children[i]->release(schema->children[i]);
                }
                delete schema->children[i];
            }
            delete[] schema->children;
        }
        auto* priv = static_cast<ArrowColumnData*>(schema->private_data);
        delete priv;
        schema->release = nullptr;
    }

    void release_arrow_array(ArrowArray* array) {
        if (!array->release)
            return;
        // Free children arrays
        if (array->children) {
            for (int64_t i = 0; i < array->n_children; ++i) {
                if (array->children[i] && array->children[i]->release) {
                    array->children[i]->release(array->children[i]);
                }
                delete array->children[i];
            }
            delete[] array->children;
        }
        auto* priv = static_cast<ArrowColumnData*>(array->private_data);
        delete priv;
        array->release = nullptr;
    }

    void release_arrow_child_schema(ArrowSchema* schema) {
        if (!schema->release)
            return;
        auto* priv = static_cast<ArrowColumnData*>(schema->private_data);
        delete priv;
        schema->release = nullptr;
    }

    void release_arrow_child_array(ArrowArray* array) {
        if (!array->release)
            return;
        auto* priv = static_cast<ArrowColumnData*>(array->private_data);
        delete priv;
        array->release = nullptr;
    }

    // Default file flags: batch compression on platforms that support it
#ifdef BCSV_HAS_BATCH_CODEC
    constexpr auto DEFAULT_FILE_FLAGS = bcsv::FileFlags::BATCH_COMPRESS;
#else
    constexpr auto DEFAULT_FILE_FLAGS = bcsv::FileFlags::NONE;
#endif

    // ── String columns collected under a released GIL ─────────────────
    //
    // The read loops run without the GIL, so string cells cannot become
    // Python objects there. They used to be copied into one std::string per
    // cell (a heap allocation for anything past the SSO size) and turned into
    // one Python str per cell afterwards. A recording's constant meta columns
    // made that the most expensive part of an all-column read.

    /// For dict-of-list results (read_batch, read_columns): runs of equal
    /// values. A constant column costs one std::string and one Python str
    /// object, referenced from every list slot; the values are unchanged.
    struct StringRuns {
        std::vector<std::string> values;
        std::vector<size_t>      counts;
        size_t                   total = 0;

        void push(std::string_view sv) {
            if (!values.empty() && values.back() == sv) {
                ++counts.back();
            } else {
                values.emplace_back(sv);
                counts.push_back(1);
            }
            ++total;
        }

        [[nodiscard]] nb::list to_list() const {
            nb::list out = nb::steal<nb::list>(PyList_New(static_cast<Py_ssize_t>(total)));
            Py_ssize_t idx = 0;
            for (size_t r = 0; r < values.size(); ++r) {
                nb::object item = nb::cast(values[r]);     // same str conversion as before
                for (size_t k = 0; k < counts[r]; ++k)
                    PyList_SetItem(out.ptr(), idx++, Py_NewRef(item.ptr()));   // steals the new ref
            }
            return out;
        }
    };

    /// For Arrow utf8 results: the offsets and data buffers themselves, built
    /// directly while reading and later handed to Arrow without a copy.
    struct ArrowStrings {
        std::vector<int32_t> offsets{0};
        std::vector<char>    data;
        size_t               total = 0;   ///< bytes requested; may pass INT32_MAX (checked at build)

        void reserve(size_t rows) { offsets.reserve(rows + 1); }

        void push(std::string_view sv) {
            total += sv.size();
            if (total <= static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
                data.insert(data.end(), sv.begin(), sv.end());
                offsets.push_back(static_cast<int32_t>(data.size()));
            }
        }
    };

    /// A failed ReaderDirectAccess::read(): past the index is an IndexError;
    /// a row inside it that cannot be read (damaged packet, a footer that
    /// disagrees with the packets) is a RuntimeError with the reader's reason -
    /// never mistaken for the end of the data.
    template<typename DaReader>
    [[noreturn]] void raise_da_read_error(const DaReader& r, size_t index) {
        if (index >= r.rowCount())
            throw nb::index_error(("Row index " + std::to_string(index) + " out of range").c_str());
        throw std::runtime_error("Row " + std::to_string(index) + ": " + r.getErrorMsg());
    }

    // ── Shared Arrow RecordBatch builder ──────────────────────────────
    // Extracted from read_to_arrow's lambda so it can be
    // reused by read_arrow_batch and other streaming consumers.

    [[nodiscard]] nb::object build_arrow_record_batch(
        nb::object                                   pa,
        size_t                                       out_cols,
        const std::vector<std::string>&              col_names,
        const std::vector<bcsv::ColumnType>&         col_types,
        size_t                                       batch_rows,
        std::vector<std::vector<uint8_t>>&           numeric_bufs,
        std::vector<ArrowStrings>&                   string_bufs) {
        ArrowSchema schema{};
        ArrowArray  array{};

        std::vector<ArrowColumnData*> alloc_privs;
        std::vector<ArrowSchema*>     alloc_child_schemas;
        std::vector<ArrowArray*>      alloc_child_arrays;

        auto cleanup = [&]() {
            for (auto* p : alloc_privs)
                delete p;
            for (auto* s : alloc_child_schemas)
                delete s;
            for (auto* a : alloc_child_arrays)
                delete a;
            delete[] schema.children;
            schema.children = nullptr;
            delete[] array.children;
            array.children = nullptr;
        };

        try {
            auto* schema_priv = new ArrowColumnData{};
            alloc_privs.push_back(schema_priv);
            schema.format       = "+s";
            schema.name         = nullptr;
            schema.metadata     = nullptr;
            schema.flags        = 0;
            schema.n_children   = static_cast<int64_t>(out_cols);
            schema.children     = new ArrowSchema*[out_cols];
            schema.dictionary   = nullptr;
            schema.release      = release_arrow_schema;
            schema.private_data = schema_priv;

            auto* array_priv = new ArrowColumnData{};
            alloc_privs.push_back(array_priv);
            array.length            = static_cast<int64_t>(batch_rows);
            array.null_count        = 0;
            array.offset            = 0;
            array.n_buffers         = 1;
            array_priv->buffer_ptrs = {nullptr};
            array.buffers           = array_priv->buffer_ptrs.data();
            array.n_children        = static_cast<int64_t>(out_cols);
            array.children          = new ArrowArray*[out_cols];
            array.dictionary        = nullptr;
            array.release           = release_arrow_array;
            array.private_data      = array_priv;

            for (size_t c = 0; c < out_cols; ++c) {
                bool is_str  = (col_types[c] == bcsv::ColumnType::STRING);
                bool is_bool = (col_types[c] == bcsv::ColumnType::BOOL);

                auto* child_schema = new ArrowSchema{};
                alloc_child_schemas.push_back(child_schema);
                auto* cs_priv = new ArrowColumnData{};
                alloc_privs.push_back(cs_priv);
                cs_priv->name_copy = new char[col_names[c].size() + 1];
                std::memcpy(cs_priv->name_copy, col_names[c].c_str(), col_names[c].size() + 1);
                child_schema->format       = bcsv_type_to_arrow_format(col_types[c]);
                child_schema->name         = cs_priv->name_copy;
                child_schema->metadata     = nullptr;
                child_schema->flags        = 0;
                child_schema->n_children   = 0;
                child_schema->children     = nullptr;
                child_schema->dictionary   = nullptr;
                child_schema->release      = release_arrow_child_schema;
                child_schema->private_data = cs_priv;
                schema.children[c]         = child_schema;

                auto* child_array = new ArrowArray{};
                alloc_child_arrays.push_back(child_array);
                auto* ca_priv = new ArrowColumnData{};
                alloc_privs.push_back(ca_priv);
                child_array->length       = static_cast<int64_t>(batch_rows);
                child_array->null_count   = 0;
                child_array->offset       = 0;
                child_array->dictionary   = nullptr;
                child_array->n_children   = 0;
                child_array->children     = nullptr;
                child_array->release      = release_arrow_child_array;
                child_array->private_data = ca_priv;

                if (is_str) {
                    auto& strings = string_bufs[c];
                    if (strings.total > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
                        throw std::overflow_error(
                            "String column '" + col_names[c] + "' exceeds 2 GB "
                                                               "Arrow utf8 offset limit (" +
                            std::to_string(strings.total) + " bytes)");
                    if (strings.offsets.size() != batch_rows + 1)
                        throw std::logic_error("Arrow string column row count mismatch");
                    ca_priv->offsets_buf     = std::move(strings.offsets);
                    ca_priv->string_data_buf = std::move(strings.data);
                    child_array->n_buffers = 3;
                    ca_priv->buffer_ptrs   = {nullptr, ca_priv->offsets_buf.data(),
                                              ca_priv->string_data_buf.data()};
                } else if (is_bool) {
                    const size_t byte_count = (batch_rows + 7) / 8;
                    ca_priv->data_buf.resize(byte_count, 0);
                    const auto& src = numeric_bufs[c];
                    for (size_t i = 0; i < batch_rows; ++i) {
                        if (src[i])
                            ca_priv->data_buf[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
                    }
                    child_array->n_buffers = 2;
                    ca_priv->buffer_ptrs   = {nullptr, ca_priv->data_buf.data()};
                } else {
                    ca_priv->data_buf      = std::move(numeric_bufs[c]);
                    child_array->n_buffers = 2;
                    ca_priv->buffer_ptrs   = {nullptr, ca_priv->data_buf.data()};
                }
                child_array->buffers = ca_priv->buffer_ptrs.data();
                array.children[c]    = child_array;
            }

            auto schema_ptr = reinterpret_cast<uintptr_t>(&schema);
            auto array_ptr  = reinterpret_cast<uintptr_t>(&array);
            auto result     = pa.attr("RecordBatch").attr("_import_from_c")(array_ptr, schema_ptr);
            alloc_privs.clear();
            alloc_child_schemas.clear();
            alloc_child_arrays.clear();
            schema.children = nullptr;
            array.children  = nullptr;
            return result;

        } catch (...) {
            cleanup();
            throw;
        }
    }

} // namespace

NB_MODULE(_bcsv, m) {
    m.doc() = "Python bindings for the BCSV (Binary CSV) library";

    // Native defaults, exposed so Python callers (and the CLI entry points in
    // parquet_utils.py) can reference one source of truth instead of repeating
    // the literal.  Repeated literals are how parquet2bcsv's --compression-level
    // ended up defaulting to 1 while parquet_to_bcsv() defaulted to 6.
    m.attr("DEFAULT_COMPRESSION_LEVEL") = bcsv::DEFAULT_COMPRESSION_LEVEL;
    m.attr("DEFAULT_PACKET_SIZE_KB") = bcsv::DEFAULT_PACKET_SIZE_KB;

    // ColumnType enum
    nb::enum_<bcsv::ColumnType>(m, "ColumnType")
        .value("BOOL", bcsv::ColumnType::BOOL)
        .value("UINT8", bcsv::ColumnType::UINT8)
        .value("UINT16", bcsv::ColumnType::UINT16)
        .value("UINT32", bcsv::ColumnType::UINT32)
        .value("UINT64", bcsv::ColumnType::UINT64)
        .value("INT8", bcsv::ColumnType::INT8)
        .value("INT16", bcsv::ColumnType::INT16)
        .value("INT32", bcsv::ColumnType::INT32)
        .value("INT64", bcsv::ColumnType::INT64)
        .value("FLOAT", bcsv::ColumnType::FLOAT)
        .value("DOUBLE", bcsv::ColumnType::DOUBLE)
        .value("STRING", bcsv::ColumnType::STRING)
        .value("FLOAT16", bcsv::ColumnType::FLOAT16)
        .value("FLOAT8_E4M3", bcsv::ColumnType::FLOAT8_E4M3)
        .value("FLOAT8_E5M2", bcsv::ColumnType::FLOAT8_E5M2)
        .export_values();

    // ColumnDefinition struct
    nb::class_<bcsv::ColumnDefinition>(m, "ColumnDefinition")
        .def(nb::init<const std::string&, bcsv::ColumnType>(),
             nb::arg("name"), nb::arg("type"))
        .def_rw("name", &bcsv::ColumnDefinition::name)
        .def_rw("type", &bcsv::ColumnDefinition::type)
        .def("__repr__", [](const bcsv::ColumnDefinition& col) {
            return "<ColumnDefinition name='" + col.name + "' type=" +
                   std::string(bcsv::toString(col.type)) + ">";
        });

    // Layout class
    nb::class_<bcsv::Layout>(m, "Layout")
        .def(nb::init<>())
        .def(nb::init<const std::vector<bcsv::ColumnDefinition>&>())
        .def("add_column", [](bcsv::Layout& layout, const bcsv::ColumnDefinition& col) { return layout.addColumn(col); }, nb::arg("column"))
        .def("add_column", [](bcsv::Layout& layout, const std::string& name, bcsv::ColumnType type) { return layout.addColumn({name, type}); }, nb::arg("name"), nb::arg("type"))
        .def("column_count", [](const bcsv::Layout& l) { return l.columnCount(); })
        .def("column_name", &bcsv::Layout::columnName, nb::arg("index"))
        .def("column_type", &bcsv::Layout::columnType, nb::arg("index"))
        .def("has_column", &bcsv::Layout::hasColumn, nb::arg("name"))
        .def("column_index", &bcsv::Layout::columnIndex, nb::arg("name"))
        .def("get_column_names", [](const bcsv::Layout& layout) {
            std::vector<std::string> names;
            for (size_t i = 0; i < layout.columnCount(); ++i) {
                names.push_back(layout.columnName(i));
            }
            return names; })
        .def("get_column_types", [](const bcsv::Layout& layout) {
            std::vector<bcsv::ColumnType> types;
            for (size_t i = 0; i < layout.columnCount(); ++i) {
                types.push_back(layout.columnType(i));
            }
            return types; })
        .def("get_column", [](const bcsv::Layout& layout, size_t index) { return bcsv::ColumnDefinition{layout.columnName(index), layout.columnType(index)}; }, nb::arg("index"))
        .def("__len__", [](const bcsv::Layout& l) { return l.columnCount(); })
        .def("__getitem__", [](const bcsv::Layout& layout, size_t index) {
            if (index >= layout.columnCount()) {
                throw nb::index_error("Column index out of range");
            }
            return bcsv::ColumnDefinition{layout.columnName(index), layout.columnType(index)}; })
        .def("__repr__", [](const bcsv::Layout& layout) {
            std::stringstream ss;
            ss << layout;
            return ss.str(); });

    // FileFlags enum — controls codec selection and file structure.
    //
    // is_flag AND is_arithmetic: nanobind maps the pair onto enum.IntFlag, which
    // is the only one of its three enum shapes that can both hold a combination
    // of bits and still convert to int. is_arithmetic alone gives IntEnum, which
    // cannot represent a combination; is_flag alone gives Flag, which can, but
    // is no longer an int (see nb_enum.cpp, "factory_name").
    //
    // Until 1.5.17 this was is_arithmetic with the operators bound by hand,
    // returning a bare int from __or__ — so BATCH_COMPRESS | ZERO_ORDER_HOLD
    // produced 9, the FileFlags parameter of every write function rejected that
    // as the wrong type, and FileFlags(9) raised ValueError. No combination of
    // flags was expressible from Python at all. IntFlag supplies |, &, ^ and ~
    // itself, so the hand-written operators are gone with it.
    nb::enum_<bcsv::FileFlags>(m, "FileFlags", nb::is_flag(), nb::is_arithmetic())
        .value("NONE", bcsv::FileFlags::NONE)
        .value("ZERO_ORDER_HOLD", bcsv::FileFlags::ZERO_ORDER_HOLD)
        .value("NO_FILE_INDEX", bcsv::FileFlags::NO_FILE_INDEX)
        .value("STREAM_MODE", bcsv::FileFlags::STREAM_MODE)
        .value("BATCH_COMPRESS", bcsv::FileFlags::BATCH_COMPRESS)
        .value("DELTA_ENCODING", bcsv::FileFlags::DELTA_ENCODING)
        .value("SCHEMA_SECTION", bcsv::FileFlags::SCHEMA_SECTION)
        .value("DELTA_SPARSE", bcsv::FileFlags::DELTA_SPARSE)
        .value("ZSTD_COMPRESS", bcsv::FileFlags::ZSTD_COMPRESS)
        .value("HEADER_METADATA", bcsv::FileFlags::HEADER_METADATA)
        .export_values();

    // Writer class - variant-based, supports runtime codec selection
    nb::class_<PyWriter>(m, "Writer")
        .def(nb::init<const bcsv::Layout&, const std::string&>(),
             nb::arg("layout"), nb::arg("row_codec") = "delta")
        .def("open", [](PyWriter& pw, const std::string& filename, bool overwrite, size_t compression_level, size_t block_size_kb, bcsv::FileFlags flags,
                        const std::optional<nb::dict>& metadata, const std::optional<nb::dict>& column_metadata,
                        const nb::object& metadata_from, const std::optional<nb::list>& metadata_columns,
                        std::optional<uint64_t> creation_time) {
            pw.invalidateCache();
            bool success = pw.visit([&](auto& w) {
                if (!w.isOpen()) {      // else open() says so; the setters would only say "call before open()"
                    // Set on every call, so that nothing of a failed open() is left.
                    w.setMetadata(header_metadata_for(w.layout(), metadata, column_metadata, metadata_from, metadata_columns));
                    w.setCreationTime(creation_time.value_or(static_cast<uint64_t>(std::time(nullptr))));
                }
                return w.open(filename, overwrite, compression_level, block_size_kb, flags);
            });
            if (!success) {
                std::string err = pw.visit([](auto& w) { return w.getErrorMsg(); });
                throw std::runtime_error("Failed to open file for writing: " + filename +
                                         (err.empty() ? "" : " (" + err + ")"));
            }
            return success; }, nb::arg("filename"), nb::arg("overwrite") = false, nb::arg("compression_level") = bcsv::DEFAULT_COMPRESSION_LEVEL, nb::arg("block_size_kb") = bcsv::DEFAULT_PACKET_SIZE_KB, nb::arg("flags") = DEFAULT_FILE_FLAGS,
             nb::kw_only(), nb::arg("metadata") = nb::none(), nb::arg("column_metadata") = nb::none(), nb::arg("metadata_from") = nb::none(),
             nb::arg("metadata_columns") = nb::none(), nb::arg("creation_time") = nb::none())
        .def("set_footer_metadata", [](PyWriter& pw, const nb::dict& metadata) {
            bcsv::Metadata footer = to_metadata(metadata);
            pw.visit([&](auto& w) { w.setFooterMetadata(std::move(footer)); }); }, nb::arg("metadata"))
        .def("write_row", [](PyWriter& pw, const nb::list& values) {
            const auto& layout = pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); });
            if (values.size() != layout.columnCount())
                throw std::runtime_error("Row length mismatch: expected " +
                    std::to_string(layout.columnCount()) + ", got " + std::to_string(values.size()));
            auto& cached_writer = pw.ensureCachedWriter();
            pw.visit([&](auto& w) {
                auto& row = w.row();
                cached_writer.write_row_fast(row, values);
                { nb::gil_scoped_release release; w.writeRow(); }
            }); })
        .def("write_rows", [](PyWriter& pw, const nb::list& rows) {
            if (rows.size() == 0) return;
            const auto& layout = pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); });
            const size_t expected = layout.columnCount();
            auto& cached_writer = pw.ensureCachedWriter();
            pw.visit([&](auto& w) {
                for (size_t i = 0; i < rows.size(); ++i) {
                    nb::list vals = nb::cast<nb::list>(rows[i]);
                    if (vals.size() != expected)
                        throw std::runtime_error("Row " + std::to_string(i) + " length mismatch: expected " +
                            std::to_string(expected) + ", got " + std::to_string(vals.size()));
                    auto& row = w.row();
                    cached_writer.write_row_fast(row, vals);
                    { nb::gil_scoped_release release; w.writeRow(); }
                }
            }); }, "Write multiple rows efficiently with batching")
        .def("close", [](PyWriter& pw) {
            nb::gil_scoped_release release;
            pw.visit([](auto& w) { w.close(); }); })
        // wait=False (1.5.23): Writer::flushAsync() — the same packet boundary,
        // compressed and written on the codec's background thread.
        .def("flush", [](PyWriter& pw, bool wait) {
            nb::gil_scoped_release release;
            pw.visit([wait](auto& w) { if (wait) w.flush(); else w.flushAsync(); }); },
            nb::arg("wait") = true)
        .def("is_open", [](PyWriter& pw) { return pw.visit([](auto& w) { return w.isOpen(); }); })
        .def("row_count", [](PyWriter& pw) { return pw.visit([](auto& w) { return w.rowCount(); }); })
        .def("row_codec", [](PyWriter& pw) -> const std::string& { return pw.codec_name_; })
        .def("compression_level", [](PyWriter& pw) { return pw.visit([](auto& w) { return w.compressionLevel(); }); })
        // The flags actually in the header, which are not necessarily the ones
        // passed to open(): the row-codec bits come from row_codec instead, so
        // the header cannot disagree with the rows. Since 1.5.17.
        .def("file_flags", [](PyWriter& pw) { return pw.visit([](auto& w) { return w.fileFlags(); }); })
        .def("layout", [](PyWriter& pw) -> const bcsv::Layout& { return pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); }); }, nb::rv_policy::reference_internal)
        .def("__enter__", [](PyWriter& pw) -> PyWriter& { return pw; }, nb::rv_policy::reference)
        .def("__exit__", [](PyWriter& pw, nb::args) { pw.visit([](auto& w) { w.close(); }); })
        .def("__repr__", [](PyWriter& pw) {
            bool open = pw.visit([](auto& w) { return w.isOpen(); });
            size_t rows = pw.visit([](auto& w) { return w.rowCount(); });
            return "<Writer codec='" + pw.codec_name_ + "' open=" +
                   (open ? "True" : "False") + " rows=" + std::to_string(rows) + ">"; })
        .def("write_batch", [](PyWriter& pw, nb::object batch) {
                if (!pw.visit([](auto& w) { return w.isOpen(); }))
                    throw std::runtime_error("Writer is not open");

                const auto& layout = pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); });
                size_t out_cols = layout.columnCount();
                if (nb::cast<int64_t>(batch.attr("num_columns")) != static_cast<int64_t>(out_cols))
                    throw std::runtime_error(
                        "batch has " + std::to_string(nb::cast<int64_t>(batch.attr("num_columns"))) +
                        " columns, layout has " + std::to_string(out_cols));

                std::vector<bcsv::ColumnType> col_types;
                std::vector<bool> is_string;
                col_types.reserve(out_cols);
                is_string.reserve(out_cols);
                for (size_t i = 0; i < out_cols; ++i) {
                    col_types.push_back(layout.columnType(i));
                    is_string.push_back(layout.columnType(i) == bcsv::ColumnType::STRING);
                }

                int64_t num_rows = nb::cast<int64_t>(batch.attr("num_rows"));
                if (num_rows == 0) return;

                auto np = nb::module_::import_("numpy");
                std::vector<const void*> bufs(out_cols, nullptr);
                std::vector<nb::object> owned_arrays(out_cols);
                std::vector<std::vector<std::string>> string_cols(out_cols);

                for (size_t c = 0; c < out_cols; ++c) {
                    nb::object col = batch.attr("column")(static_cast<int64_t>(c));
                    if (is_string[c]) {
                        string_cols[c].reserve(num_rows);
                        nb::list pylist = nb::cast<nb::list>(col.attr("to_pylist")());
                        for (int64_t i = 0; i < num_rows; ++i) {
                            nb::handle item = pylist[i];
                            string_cols[c].emplace_back(item.is_none() ? "" : nb::cast<std::string>(item));
                        }
                    } else {
                        owned_arrays[c] = arrow_to_column_array(np, col, col_types[c], layout.columnName(c));
                        bufs[c] = reinterpret_cast<const void*>(
                            nb::cast<intptr_t>(owned_arrays[c].attr("ctypes").attr("data")));
                    }
                }

                {
                    nb::gil_scoped_release rel;
                    pw.visit([&bufs, &string_cols, &col_types, &is_string,
                              out_cols, num_rows](auto& w) {
                        ColumnStorePlan plan;
                        std::vector<size_t> str_cols;
                        for (size_t c = 0; c < out_cols; ++c) {
                            if (is_string[c]) str_cols.push_back(c);
                            else              plan.add(col_types[c], c, bufs[c]);
                        }
                        auto& row = w.row();
                        for (int64_t r = 0; r < num_rows; ++r) {
                            store_row_grouped(plan, row, static_cast<size_t>(r));
                            for (size_t c : str_cols)
                                row.set(c, string_cols[c][r]);
                            w.writeRow();
                        }
                    });
                } }, nb::arg("batch"), "Write a pa.RecordBatch to the currently open BCSV file.");

#ifdef BCSV_HAS_ASYNC_WRITER
    // ── AsyncWriter binding (ADR-0017, 1.6.1) ───────────────────────────
    nb::class_<PyAsyncWriter>(m, "AsyncWriter",
        "Writer whose row encoding, compression and file I/O run on a worker thread. "
        "Files are byte-identical to Writer; flush() waits for durability, "
        "flush(wait=False) only enqueues the flush point.")
        .def(nb::init<const bcsv::Layout&, const std::string&, size_t>(),
             nb::arg("layout"), nb::arg("row_codec") = "delta",
             nb::arg("queue_rows") = bcsv::DEFAULT_ASYNC_QUEUE_ROWS)
        .def("open", [](PyAsyncWriter& pw, const std::string& filename, bool overwrite,
                        size_t compression_level, size_t block_size_kb, bcsv::FileFlags flags,
                        const std::optional<nb::dict>& metadata, const std::optional<nb::dict>& column_metadata,
                        const nb::object& metadata_from, const std::optional<nb::list>& metadata_columns,
                        std::optional<uint64_t> creation_time) {
            pw.cached_row_writer.reset();
            bool success = pw.visit([&](auto& w) {
                if (!w.isOpen()) {      // else open() says so; the setters would only say "call before open()"
                    w.setMetadata(header_metadata_for(w.layout(), metadata, column_metadata, metadata_from, metadata_columns));
                    w.setCreationTime(creation_time.value_or(static_cast<uint64_t>(std::time(nullptr))));
                }
                return w.open(filename, overwrite, compression_level, block_size_kb, flags);
            });
            if (!success) {
                std::string err = pw.visit([](auto& w) { return w.getErrorMsg(); });
                throw std::runtime_error("Failed to open file for writing: " + filename +
                                         (err.empty() ? "" : " (" + err + ")"));
            }
            return success; }, nb::arg("filename"), nb::arg("overwrite") = false,
             nb::arg("compression_level") = bcsv::DEFAULT_COMPRESSION_LEVEL,
             nb::arg("block_size_kb") = bcsv::DEFAULT_PACKET_SIZE_KB,
             nb::arg("flags") = DEFAULT_FILE_FLAGS,
             nb::kw_only(), nb::arg("metadata") = nb::none(), nb::arg("column_metadata") = nb::none(),
             nb::arg("metadata_from") = nb::none(), nb::arg("metadata_columns") = nb::none(),
             nb::arg("creation_time") = nb::none())
        .def("set_footer_metadata", [](PyAsyncWriter& pw, const nb::dict& metadata) {
            bcsv::Metadata footer = to_metadata(metadata);
            pw.visit([&](auto& w) { w.setFooterMetadata(std::move(footer)); });
        }, nb::arg("metadata"))
        .def("write_row", [](PyAsyncWriter& pw, const nb::list& values) {
            const auto& layout = pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); });
            if (values.size() != layout.columnCount())
                throw std::runtime_error("Row length mismatch: expected " +
                    std::to_string(layout.columnCount()) + ", got " + std::to_string(values.size()));
            pw.writeOne(values); })
        .def("write_rows", [](PyAsyncWriter& pw, const nb::list& rows) {
            if (rows.size() == 0) return;
            const auto& layout = pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); });
            const size_t expected = layout.columnCount();
            for (size_t i = 0; i < rows.size(); ++i) {
                nb::list vals = nb::cast<nb::list>(rows[i]);
                if (vals.size() != expected)
                    throw std::runtime_error("Row " + std::to_string(i) + " length mismatch: expected " +
                        std::to_string(expected) + ", got " + std::to_string(vals.size()));
                pw.writeOne(vals);
            } })
        .def("flush", [](PyAsyncWriter& pw, bool wait) {
            nb::gil_scoped_release release;
            pw.visit([wait](auto& w) { if (wait) w.flush(); else w.flushAsync(); }); },
            nb::arg("wait") = true,
            "wait=True: return once every earlier row is in the OS (like Writer.flush). "
            "wait=False: enqueue the flush point and return.")
        .def("close", [](PyAsyncWriter& pw) {
            nb::gil_scoped_release release;
            pw.visit([](auto& w) { w.close(); }); })
        .def("is_open", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.isOpen(); }); })
        .def("is_async", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.isAsync(); }); })
        .def("is_poisoned", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.isPoisoned(); }); })
        .def("row_count", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.rowCount(); }); })
        .def("rows_written", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.rowsWritten(); }); })
        .def("pending", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.pending(); }); })
        .def("queue_capacity", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.queueCapacity(); }); })
        .def("row_codec", [](PyAsyncWriter& pw) -> const std::string& { return pw.codec_name_; })
        .def("compression_level", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.compressionLevel(); }); })
        .def("file_flags", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.fileFlags(); }); })
        .def("error_msg", [](PyAsyncWriter& pw) { return pw.visit([](auto& w) { return w.getErrorMsg(); }); })
        .def("layout", [](PyAsyncWriter& pw) -> const bcsv::Layout& { return pw.visit([](auto& w) -> const bcsv::Layout& { return w.layout(); }); }, nb::rv_policy::reference_internal)
        .def("__enter__", [](PyAsyncWriter& pw) -> PyAsyncWriter& { return pw; }, nb::rv_policy::reference)
        .def("__exit__", [](PyAsyncWriter& pw, nb::args) {
            nb::gil_scoped_release release;
            pw.visit([](auto& w) { w.close(); }); })
        .def("__repr__", [](PyAsyncWriter& pw) {
            bool open = pw.visit([](auto& w) { return w.isOpen(); });
            size_t rows = pw.visit([](auto& w) { return w.rowCount(); });
            return "<AsyncWriter codec='" + pw.codec_name_ + "' open=" +
                   (open ? "True" : "False") + " rows=" + std::to_string(rows) + ">"; });
    m.attr("DEFAULT_ASYNC_QUEUE_ROWS") = bcsv::DEFAULT_ASYNC_QUEUE_ROWS;
#endif

    // ── Reader binding ─────────────────────────────────────────────────

    using ReaderT   = bcsv::Reader<bcsv::Layout>;
    auto reader_cls = nb::class_<ReaderT>(m, "Reader")
                          .def(nb::init<>())
                          .def("open", [](ReaderT& reader, const std::string& filename) {
            open_reader(reader, filename);
            return true; }, nb::arg("filename"))
                          .def("layout", &ReaderT::layout, nb::rv_policy::reference_internal)
                          .def("read_next", [](ReaderT& r) {
            nb::gil_scoped_release release;
            return next_row(r); })
                          .def("close", [](ReaderT& reader) { nb::gil_scoped_release release; reader.close(); })
                          .def("is_open", &ReaderT::isOpen)
                          .def("file_flags", [](ReaderT& r) { return r.fileFlags(); })
                          .def("compression_level", [](ReaderT& r) { return r.compressionLevel(); })
                          .def("row_pos", &ReaderT::rowPos)
                          .def("version_string", [](ReaderT& r) { return r.fileHeader().versionString(); })
                          .def("creation_time", [](ReaderT& r) { return r.fileHeader().getCreationTime(); })
                          .def("count_rows", [](ReaderT& reader) -> size_t {
             if (!reader.isOpen())
                 throw std::runtime_error("Reader is not open");
             bcsv::ReaderDirectAccess<bcsv::Layout> da;
             size_t count;
             {
                 nb::gil_scoped_release release;
                 if (!da.open(reader.filePath()))
                     throw std::runtime_error("Cannot count the rows of " + reader.filePath().string() + ": " + da.getErrorMsg());
                 count = da.rowCount();
                 da.close();
             }
             return count; }, "Count the total number of rows in the file")
                          .def("row_value", [](ReaderT& reader, size_t col) -> nb::object {
            const auto& layout = reader.layout();
            if (col >= layout.columnCount())
                throw nb::index_error(("Column index " + std::to_string(col) + " out of range").c_str());
            require_current_row(reader.rowPos());
            return extract_column_value(reader.row(), col, layout.columnType(col)); }, nb::arg("column"), "Get a typed value from the current row by column index")
                          .def("row_dict", [](ReaderT& reader) -> nb::dict {
            require_current_row(reader.rowPos());
            const auto& layout = reader.layout();
            nb::dict result;
            const auto& row = reader.row();
            for (size_t i = 0; i < layout.columnCount(); ++i)
                result[nb::cast(layout.columnName(i))] =
                    extract_column_value(row, i, layout.columnType(i));
            return result; }, "Get the current row as a dict {column_name: value}")
                          .def("read_batch", [](ReaderT& r, size_t batch_size) -> nb::object {
            const auto& layout = r.layout();
            const size_t num_cols = layout.columnCount();
            if (num_cols == 0)
                throw std::runtime_error("Reader has no columns");

            // Cache column metadata
            const auto& col_types = layout.columnTypes();
            std::vector<bool> is_str(num_cols, false);
            for (size_t c = 0; c < num_cols; ++c)
                is_str[c] = (col_types[c] == bcsv::ColumnType::STRING);

            // Allocate numpy arrays (numeric) and string collectors (strings)
            NumpyColumnAllocator alloc;
            std::vector<nb::object> arrays(num_cols);
            std::vector<void*> bufs(num_cols, nullptr);
            std::vector<StringRuns> string_cols(num_cols);

            for (size_t c = 0; c < num_cols; ++c) {
                if (!is_str[c])            // strings: collected as runs, see StringRuns
                    arrays[c] = alloc.alloc(col_types[c], batch_size, bufs[c]);
            }

            // Bucket the numeric columns by type once (see ColumnFillPlan).
            ColumnFillPlan plan;
            std::vector<size_t> str_cols;
            for (size_t c = 0; c < num_cols; ++c) {
                if (is_str[c]) str_cols.push_back(c);
                else           plan.add(col_types[c], c, bufs[c]);
            }

            // Read loop under GIL release
            size_t rows_read = 0;
            {
                nb::gil_scoped_release release;
                while (rows_read < batch_size && next_row(r)) {
                    const auto& row = r.row();
                    fill_row_grouped(plan, row, rows_read);
                    for (size_t c : str_cols)
                        string_cols[c].push(row.template get<std::string_view>(c));
                    ++rows_read;
                }
            }

            if (rows_read == 0) return nb::none();

            // Build result dict
            nb::dict result;
            for (size_t c = 0; c < num_cols; ++c) {
                const std::string& col_name = layout.columnName(c);
                if (is_str[c]) {
                    result[nb::cast(col_name)] = string_cols[c].to_list();
                } else {
                    if (rows_read < batch_size) {
                        // Slice to actual row count
                        auto stop = nb::int_(static_cast<int64_t>(rows_read));
                        auto sl = nb::steal(PySlice_New(Py_None, stop.ptr(), Py_None));
                        arrays[c] = arrays[c][sl];
                    }
                    result[nb::cast(col_name)] = std::move(arrays[c]);
                }
            }
            return result; }, nb::arg("batch_size") = 10000, "Read up to batch_size rows into a dict of numpy arrays/lists. Returns None at EOF.");
    bind_reader_iteration<ReaderT>(reader_cls);
    bind_file_metadata<ReaderT>(reader_cls);
    reader_cls.def("__repr__", [](ReaderT& r) {
        bool   open = r.isOpen();
        size_t pos  = r.rowPos();
        return std::string("<Reader open=") + (open ? "True" : "False") +
               " row_pos=" + std::to_string(pos) + ">";
    });

    // Utility functions
    m.def("type_to_string", [](bcsv::ColumnType t) { return std::string(bcsv::toString(t)); }, "Convert ColumnType to string");

    // ── CsvWriter binding ──────────────────────────────────────────────

    using CsvWriterT    = bcsv::CsvWriter<bcsv::Layout>;
    auto csv_writer_cls = nb::class_<CsvWriterT>(m, "CsvWriter")
                              .def(nb::init<const bcsv::Layout&, char, char>(),
                                   nb::arg("layout"), nb::arg("delimiter") = ',', nb::arg("decimal_sep") = '.')
                              .def("open", [](CsvWriterT& w, const std::string& filename, bool overwrite, bool include_header) {
            bool success = w.open(filename, overwrite, include_header);
            if (!success) {
                std::string err = w.getErrorMsg();
                if (err.empty()) err = "Failed to open CSV file for writing: " + filename;
                throw std::runtime_error(err);
            }
            return success; }, nb::arg("filename"), nb::arg("overwrite") = false, nb::arg("include_header") = true)
                              .def("close", [](CsvWriterT& w) { w.close(); })
                              .def("is_open", &CsvWriterT::isOpen)
                              .def("row_count", &CsvWriterT::rowCount)
                              .def("layout", &CsvWriterT::layout, nb::rv_policy::reference_internal)
                              .def("delimiter", &CsvWriterT::delimiter)
                              .def("decimal_separator", &CsvWriterT::decimalSeparator)
                              .def("__enter__", [](CsvWriterT& w) -> CsvWriterT& { return w; }, nb::rv_policy::reference)
                              .def("__exit__", [](CsvWriterT& w, nb::args) { w.close(); });
    bind_writer_rows<CsvWriterT>(csv_writer_cls);

    // ── CsvReader binding ──────────────────────────────────────────────

    using CsvReaderT    = bcsv::CsvReader<bcsv::Layout>;
    auto csv_reader_cls = nb::class_<CsvReaderT>(m, "CsvReader")
                              .def(nb::init<const bcsv::Layout&, char, char>(),
                                   nb::arg("layout"), nb::arg("delimiter") = ',', nb::arg("decimal_sep") = '.')
                              .def("open", [](CsvReaderT& r, const std::string& filename, bool has_header) {
            bool success = r.open(filename, has_header);
            if (!success) {
                std::string err = r.getErrorMsg();
                if (err.empty()) err = "Failed to open CSV file for reading: " + filename;
                throw std::runtime_error(err);
            }
            return success; }, nb::arg("filename"), nb::arg("has_header") = true)
                              .def("read_next", &next_row<CsvReaderT>)
                              .def("close", [](CsvReaderT& r) { r.close(); })
                              .def("is_open", &CsvReaderT::isOpen)
                              .def("row_pos", &CsvReaderT::rowPos)
                              .def("file_line", &CsvReaderT::fileLine)
                              .def("layout", &CsvReaderT::layout, nb::rv_policy::reference_internal)
                              .def("delimiter", &CsvReaderT::delimiter)
                              .def("decimal_separator", &CsvReaderT::decimalSeparator)
                              .def("error_msg", &CsvReaderT::getErrorMsg)
                              .def("parse_error_count", &CsvReaderT::parseErrorCount);
    bind_reader_iteration<CsvReaderT>(csv_reader_cls);

    // ── ReaderDirectAccess binding ─────────────────────────────────────

    using DaReaderT = bcsv::ReaderDirectAccess<bcsv::Layout>;
    auto da_reader_cls = nb::class_<DaReaderT>(m, "ReaderDirectAccess");
    bind_file_metadata<DaReaderT>(da_reader_cls);
    da_reader_cls
        .def(nb::init<>())
        .def("open", [](DaReaderT& r, const std::string& filename, bool rebuild_footer) {
            open_reader(r, filename, rebuild_footer);
            return true; }, nb::arg("filename"), nb::arg("rebuild_footer") = false)
        .def("read", [](DaReaderT& r, size_t index) {
            bool success;
            { nb::gil_scoped_release release; success = r.read(index); }
            if (!success) raise_da_read_error(r, index);
            return row_to_list(r.row(), r.layout()); }, nb::arg("index"))
        .def("row_count", &DaReaderT::rowCount)
        .def("layout", &DaReaderT::layout, nb::rv_policy::reference_internal)
        .def("close", [](DaReaderT& r) { nb::gil_scoped_release release; r.close(); })
        .def("is_open", &DaReaderT::isOpen)
        .def("file_flags", [](DaReaderT& r) { return r.fileFlags(); })
        .def("compression_level", [](DaReaderT& r) { return r.compressionLevel(); })
        .def("version_string", [](DaReaderT& r) { return r.fileHeader().versionString(); })
        .def("creation_time", [](DaReaderT& r) { return r.fileHeader().getCreationTime(); })
        .def("__enter__", [](DaReaderT& r) -> DaReaderT& { return r; }, nb::rv_policy::reference)
        .def("__exit__", [](DaReaderT& r, nb::args) { r.close(); })
        .def("__len__", &DaReaderT::rowCount)
        .def("__getitem__", [](DaReaderT& r, size_t index) {
            bool success;
            { nb::gil_scoped_release release; success = r.read(index); }
            if (!success) raise_da_read_error(r, index);
            return row_to_list(r.row(), r.layout()); })
        .def("read_arrow_batch", [](DaReaderT& r, size_t start_row, size_t batch_size, const std::optional<nb::list>& columns) -> nb::object {
                if (!r.isOpen())
                    throw std::runtime_error("Reader is not open");

                const auto& layout = r.layout();
                std::vector<size_t> col_indices;
                std::vector<std::string> col_names;
                std::vector<bcsv::ColumnType> col_types;

                if (columns.has_value()) {
                    const nb::list& cols = columns.value();
                    for (size_t i = 0; i < cols.size(); ++i) {
                        std::string name = nb::cast<std::string>(cols[i]);
                        if (!layout.hasColumn(name))
                            throw std::runtime_error("Column not found: " + name);
                        size_t idx = layout.columnIndex(name);
                        col_indices.push_back(idx);
                        col_names.push_back(name);
                        col_types.push_back(layout.columnType(idx));
                    }
                } else {
                    for (size_t i = 0; i < layout.columnCount(); ++i) {
                        col_indices.push_back(i);
                        col_names.push_back(layout.columnName(i));
                        col_types.push_back(layout.columnType(i));
                    }
                }

                // The buffers are for the rows that are there: 512,000 by default is much for many columns.
                batch_size = std::min(batch_size, r.rowCount() - std::min(start_row, r.rowCount()));

                size_t out_cols = col_names.size();
                std::vector<std::vector<uint8_t>> numeric_bufs(out_cols);
                std::vector<ArrowStrings> string_bufs(out_cols);
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] == bcsv::ColumnType::STRING)
                        string_bufs[c].reserve(batch_size);
                    else
                        numeric_bufs[c].resize(batch_size * buffer_item_size(col_types[c]));
                }

                // Bucket the numeric columns by type once, so the row loop below
                // costs a typed load + store per cell instead of a switch.
                ColumnFillPlan plan;
                std::vector<size_t> str_cols;
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] == bcsv::ColumnType::STRING)
                        str_cols.push_back(c);
                    else
                        plan.add(col_types[c], col_indices[c], numeric_bufs[c].data());
                }

                size_t actual = 0;
                {
                    nb::gil_scoped_release rel;
                    for (size_t ri = 0; ri < batch_size; ++ri) {
                        if (!r.read(start_row + ri)) break;
                        const auto& row = r.row();
                        fill_row_grouped(plan, row, ri);
                        for (size_t c : str_cols)
                            string_bufs[c].push(row.template get<std::string_view>(col_indices[c]));
                        ++actual;
                    }
                }
                // Stopped short inside the index: a row could not be read
                // (damaged packet, footer inconsistent with the packets).
                if (actual < batch_size && start_row + actual < r.rowCount())
                    raise_da_read_error(r, start_row + actual);
                if (actual == 0) return nb::none();

                if (actual < batch_size) {
                    for (size_t c = 0; c < out_cols; ++c)
                        if (col_types[c] != bcsv::ColumnType::STRING)
                            numeric_bufs[c].resize(actual * buffer_item_size(col_types[c]));
                }

                nb::object pa = nb::module_::import_("pyarrow");
                return build_arrow_record_batch(pa, out_cols, col_names, col_types,
                                                actual, numeric_bufs, string_bufs); }, nb::arg("start_row") = 0, nb::arg("batch_size") = 512000, nb::arg("columns") = nb::none(), "Read up to batch_size rows starting at start_row into a pa.RecordBatch. Returns None at EOF.")
        .def("__repr__", [](DaReaderT& r) {
            bool open = r.isOpen();
            size_t rows = open ? r.rowCount() : 0;
            return std::string("<ReaderDirectAccess open=") + (open ? "True" : "False") +
                   " rows=" + std::to_string(rows) + ">"; });

    // ── Sampler enums ──────────────────────────────────────────────────

    nb::enum_<bcsv::SamplerMode>(m, "SamplerMode")
        .value("TRUNCATE", bcsv::SamplerMode::TRUNCATE)
        .value("EXPAND", bcsv::SamplerMode::EXPAND)
        .export_values();

    nb::enum_<bcsv::SamplerErrorPolicy>(m, "SamplerErrorPolicy")
        .value("THROW", bcsv::SamplerErrorPolicy::THROW)
        .value("SKIP_ROW", bcsv::SamplerErrorPolicy::SKIP_ROW)
        .value("SATURATE", bcsv::SamplerErrorPolicy::SATURATE)
        .export_values();

    nb::class_<bcsv::SamplerCompileResult>(m, "SamplerCompileResult")
        .def_ro("success", &bcsv::SamplerCompileResult::success)
        .def_ro("error_msg", &bcsv::SamplerCompileResult::error_msg)
        .def_ro("error_position", &bcsv::SamplerCompileResult::error_position)
        .def("__bool__", [](const bcsv::SamplerCompileResult& r) { return r.success; })
        .def("__repr__", [](const bcsv::SamplerCompileResult& r) {
            if (r.success)
                return std::string("<SamplerCompileResult: OK>");
            return std::string("<SamplerCompileResult: ERROR at pos ") +
                   std::to_string(r.error_position) + ": " + r.error_msg + ">";
        });

    // ── Sampler binding ────────────────────────────────────────────────

    nb::class_<PySampler>(m, "Sampler")
        .def(nb::init<bcsv::Reader<bcsv::Layout>&>(),
             nb::arg("reader"), nb::keep_alive<1, 2>())
        .def("set_conditional", [](PySampler& s, const std::string& expr) { return s.setConditional(expr); }, nb::arg("expr"))
        .def("get_conditional", &PySampler::getConditional)
        .def("set_selection", [](PySampler& s, const std::string& expr) { return s.setSelection(expr); }, nb::arg("expr"))
        .def("get_selection", &PySampler::getSelection)
        .def("set_mode", &PySampler::setMode, nb::arg("mode"))
        .def("get_mode", &PySampler::getMode)
        .def("set_error_policy", &PySampler::setErrorPolicy, nb::arg("policy"))
        .def("get_error_policy", &PySampler::getErrorPolicy)
        .def("output_layout", &PySampler::outputLayout, nb::rv_policy::reference_internal)
        .def("next", [](PySampler& s) {
            bool has_next;
            {
                nb::gil_scoped_release release;
                has_next = s.next_row();
            }
            return has_next; })
        .def("row", [](PySampler& s) {
            require_current_row(s.sourceRowPos());
            const auto& row = s.row();
            return row_to_list(row, row.layout()); })
        .def("source_row_pos", &PySampler::sourceRowPos)
        .def("bulk", [](PySampler& s) {
            nb::list result;
            while (true) {
                bool has_next;
                {
                    nb::gil_scoped_release release;
                    has_next = s.next_row();
                }
                if (!has_next) break;
                const auto& row = s.row();
                result.append(row_to_list(row, row.layout()));
            }
            return result; })
        .def("is_conditional_passthrough", &PySampler::isConditionalPassthrough)
        .def("is_selection_passthrough", &PySampler::isSelectionPassthrough)
        .def("window_capacity", &PySampler::windowCapacity)
        .def("disassemble", &PySampler::disassemble)
        .def("__iter__", [](PySampler& s) -> PySampler& { return s; }, nb::rv_policy::reference)
        .def("__next__", [](PySampler& s) -> nb::object {
            bool has_next;
            {
                nb::gil_scoped_release release;
                has_next = s.next_row();
            }
            if (!has_next) throw nb::stop_iteration();
            const auto& row = s.row();
            return row_to_list(row, row.layout()); });

    // ── Columnar I/O: read_columns ─────────────────────────────────────

    m.def("read_columns", [](const std::string& filename) -> nb::dict {
        // Phase 1: Single open via ReaderDirectAccess for count + sequential read
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        open_reader(reader, filename, true);
        const size_t num_rows = reader.rowCount();
        const auto& layout = reader.layout();
        const size_t num_cols = layout.columnCount();
        if (num_cols == 0)
            throw std::runtime_error("File has no columns: " + filename);

        // Cache column metadata
        std::vector<std::string> col_names(num_cols);
        std::vector<bcsv::ColumnType> col_types(num_cols);
        std::vector<bool> is_string(num_cols, false);
        for (size_t i = 0; i < num_cols; ++i) {
            col_names[i] = layout.columnName(i);
            col_types[i] = layout.columnType(i);
            is_string[i] = (col_types[i] == bcsv::ColumnType::STRING);
        }

        // Phase 2: Allocate numpy arrays (numeric) and string collectors (strings).
        // The rows are what the packets hold - what the sequential Reader
        // delivers. The footer's row count only sizes the first allocation:
        // a footer that disagrees with the packets, or a stream-mode file
        // that has none, must not decide how far the loop below writes.
        NumpyColumnAllocator alloc;
        std::vector<nb::object> arrays(num_cols);
        std::vector<void*> bufs(num_cols, nullptr);
        std::vector<StringRuns> string_cols(num_cols);
        size_t capacity = num_rows;
        bool   grown    = false;

        for (size_t c = 0; c < num_cols; ++c) {
            if (!is_string[c])             // strings: collected as runs, see StringRuns
                arrays[c] = alloc.alloc(col_types[c], capacity, bufs[c]);
        }

        // Bucket the numeric columns by type once (see ColumnFillPlan).
        ColumnFillPlan plan;
        std::vector<size_t> str_cols;
        for (size_t c = 0; c < num_cols; ++c) {
            if (is_string[c]) str_cols.push_back(c);
            else              plan.add(col_types[c], c, bufs[c]);
        }

        // More rows than the footer said: move to arrays twice the size.
        // Called with the GIL released; takes it to allocate.
        auto grow = [&](size_t rows_held) {
            nb::gil_scoped_acquire acquire;
            capacity = std::max<size_t>(2 * capacity, 1024);
            plan = ColumnFillPlan{};
            for (size_t c = 0; c < num_cols; ++c) {
                if (is_string[c]) continue;
                void* buf = nullptr;
                nb::object arr = alloc.alloc(col_types[c], capacity, buf);
                std::memcpy(buf, bufs[c], rows_held * buffer_item_size(col_types[c]));
                arrays[c] = std::move(arr);
                bufs[c]   = buf;
                plan.add(col_types[c], c, buf);
            }
            grown = true;
        };

        // Phase 3: Entire read loop under GIL release — strings stay in C++
        size_t row_idx = 0;
        {
            nb::gil_scoped_release release;
            while (next_row(reader)) {
                if (row_idx == capacity) [[unlikely]] grow(row_idx);
                const auto& row = reader.row();
                fill_row_grouped(plan, row, row_idx);
                for (size_t c : str_cols)
                    string_cols[c].push(row.template get<std::string_view>(c));
                ++row_idx;
            }
            reader.close();
        }

        // Phase 4: Build result dict — convert C++ strings to Python lists.
        // Fewer rows than allocated: trim (a copy after growing, so the
        // spare half is not kept alive by a view).
        nb::dict result;
        for (size_t c = 0; c < num_cols; ++c) {
            if (is_string[c]) {
                result[nb::cast(col_names[c])] = string_cols[c].to_list();
            } else {
                if (row_idx < capacity) {
                    auto stop = nb::int_(static_cast<int64_t>(row_idx));
                    auto sl = nb::steal(PySlice_New(Py_None, stop.ptr(), Py_None));
                    arrays[c] = arrays[c][sl];
                    if (grown) arrays[c] = arrays[c].attr("copy")();
                }
                result[nb::cast(col_names[c])] = std::move(arrays[c]);
            }
        }
        return result; }, nb::arg("filename"), "Read a BCSV file into a dict of numpy arrays (numeric) and lists (strings)");

    // ── Columnar I/O: write_columns ────────────────────────────────────

    m.def("write_columns", [](const std::string& filename, const nb::dict& columns, const nb::list& col_order, const nb::list& col_types_py, const std::string& row_codec, size_t compression_level, bcsv::FileFlags flags, const std::optional<nb::dict>& metadata, std::optional<uint64_t> creation_time) {
        // Build layout
        const size_t num_cols = col_order.size();
        if (num_cols == 0)
            throw std::runtime_error("Cannot write file with empty layout");
        if (col_types_py.size() != num_cols) {
            throw std::runtime_error("col_order and col_types must have equal length");
        }

        bcsv::Layout layout;
        std::vector<bcsv::ColumnType> col_types(num_cols);
        std::vector<std::string> col_names(num_cols);
        for (size_t i = 0; i < num_cols; ++i) {
            col_names[i] = nb::cast<std::string>(col_order[i]);
            col_types[i] = nb::cast<bcsv::ColumnType>(col_types_py[i]);
            layout.addColumn({col_names[i], col_types[i]});
        }

        // Gather column data — numpy arrays and pre-extract strings into C++ vectors
        std::vector<const void*> bufs(num_cols, nullptr);
        std::vector<nb::object> owned_arrays(num_cols);
        std::vector<std::vector<std::string>> string_cols(num_cols);
        std::vector<bool> is_string(num_cols, false);
        size_t num_rows = 0;
        auto np = nb::module_::import_("numpy");

        for (size_t c = 0; c < num_cols; ++c) {
            nb::object col_data = columns[nb::cast(col_names[c])];
            size_t col_len = 0;
            if (col_types[c] == bcsv::ColumnType::STRING) {
                is_string[c] = true;
                nb::list str_list = nb::cast<nb::list>(col_data);
                col_len = str_list.size();
                string_cols[c].reserve(col_len);
                for (size_t i = 0; i < col_len; ++i) {
                    string_cols[c].emplace_back(nb::cast<std::string>(str_list[i]));
                }
            } else {
                owned_arrays[c] = to_column_array(np, col_data, col_types[c], col_names[c]);
                bufs[c] = reinterpret_cast<const void*>(
                    nb::cast<intptr_t>(owned_arrays[c].attr("ctypes").attr("data")));
                col_len = static_cast<size_t>(nb::cast<int64_t>(owned_arrays[c].attr("size")));
            }
            if (c == 0) {
                num_rows = col_len;
            } else if (col_len != num_rows) {
                throw std::runtime_error("Column '" + col_names[c] +
                    "' has " + std::to_string(col_len) + " rows, expected " +
                    std::to_string(num_rows));
            }
        }

        // Write via shared helper
        write_columnar_core(layout, row_codec, filename, num_rows, num_cols,
                            bufs, string_cols, is_string, col_types,
                            compression_level, flags, to_metadata(metadata), creation_time); }, nb::arg("filename"), nb::arg("columns"), nb::arg("col_order"), nb::arg("col_types"), nb::arg("row_codec") = "delta", nb::arg("compression_level") = bcsv::DEFAULT_COMPRESSION_LEVEL, nb::arg("flags") = DEFAULT_FILE_FLAGS, nb::kw_only(), nb::arg("metadata") = nb::none(), nb::arg("creation_time") = nb::none(), "Write a dict of numpy arrays/lists to a BCSV file");

    // ── Arrow C Data Interface: read_to_arrow ──────────────────────────

    m.def("read_to_arrow", [](const std::string& filename, const std::optional<nb::list>& columns, int64_t chunk_size, bool dictionary) -> nb::object {
        // Import pyarrow (optional dependency)
        nb::object pa;
        try {
            pa = nb::module_::import_("pyarrow");
        } catch (...) {
            throw std::runtime_error(
                "pyarrow is required for Arrow interop. Install it with: pip install pyarrow");
        }

        // Open the file
        bcsv::ReaderDirectAccess<bcsv::Layout> reader;
        open_reader(reader, filename, true);
        const size_t total_rows = reader.rowCount();
        const auto& layout = reader.layout();
        const size_t num_cols = layout.columnCount();
        if (num_cols == 0)
            throw std::runtime_error("File has no columns: " + filename);

        // Determine which columns to read
        std::vector<size_t> col_indices;
        std::vector<std::string> col_names;
        std::vector<bcsv::ColumnType> col_types;
        if (columns.has_value()) {
            const nb::list& cols = columns.value();
            for (size_t i = 0; i < cols.size(); ++i) {
                std::string name = nb::cast<std::string>(cols[i]);
                if (!layout.hasColumn(name))
                    throw std::runtime_error("Column not found: " + name);
                size_t idx = layout.columnIndex(name);
                col_indices.push_back(idx);
                col_names.push_back(name);
                col_types.push_back(layout.columnType(idx));
            }
        } else {
            for (size_t i = 0; i < num_cols; ++i) {
                col_indices.push_back(i);
                col_names.push_back(layout.columnName(i));
                col_types.push_back(layout.columnType(i));
            }
        }
        const size_t out_cols = col_indices.size();

        // Column-projected decode (ADR-0018, 1.6.1): with a column selection,
        // decode only the selected columns where the row codec supports it
        // (delta / Delta002). Other row codecs decode every column and give
        // the same output; the packet is still read and decompressed whole.
        if (columns.has_value() && out_cols > 0) {
            std::vector<bool> wanted(num_cols, false);
            for (size_t idx : col_indices) wanted[idx] = true;
            reader.setDecodeMask(wanted);
        }

        auto finish = [&](nb::object table) {
            for (size_t c = 0; dictionary && c < out_cols; ++c) {
                if (col_types[c] == bcsv::ColumnType::STRING)
                    table = table.attr("set_column")(c, col_names[c], table.attr("column")(c).attr("dictionary_encode")());
            }
            return table;
        };

        // Read data — either chunked or full. The rows are what the packets
        // hold, i.e. what the sequential Reader delivers; the footer's row
        // count (total_rows) only sizes buffers. A footer that disagrees with
        // the packets, or a stream-mode file without one, must not decide how
        // far a loop writes.
        if (chunk_size > 0) {
            // Chunked reading: return a list of RecordBatches. A chunk is
            // allocated only once readNext() has a row for it, sized by the
            // rows the footer still announces (a full chunk past them).
            nb::list batches;
            size_t rows_read = 0;

            while (true) {
                bool have_row;
                {
                    nb::gil_scoped_release release;
                    have_row = next_row(reader);
                }
                if (!have_row) break;
                const size_t batch_rows = rows_read < total_rows
                    ? std::min(static_cast<size_t>(chunk_size), total_rows - rows_read)
                    : static_cast<size_t>(chunk_size);
                // Allocate per-chunk buffers
                std::vector<std::vector<uint8_t>> numeric_bufs(out_cols);
                std::vector<ArrowStrings> string_bufs(out_cols);
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] == bcsv::ColumnType::STRING)
                        string_bufs[c].reserve(batch_rows);
                    else
                        numeric_bufs[c].resize(batch_rows * buffer_item_size(col_types[c]));
                }

                // Bucket the numeric columns by type once (see ColumnFillPlan).
                // Rebuilt per chunk because the buffers are reallocated each time.
                ColumnFillPlan plan;
                std::vector<size_t> str_cols;
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] == bcsv::ColumnType::STRING)
                        str_cols.push_back(c);
                    else
                        plan.add(col_types[c], col_indices[c], numeric_bufs[c].data());
                }

                // Read chunk under GIL release; the first row is already read.
                size_t actual_rows = 0;
                {
                    nb::gil_scoped_release release;
                    do {
                        const auto& row = reader.row();
                        fill_row_grouped(plan, row, actual_rows);
                        for (size_t c : str_cols)
                            string_bufs[c].push(row.template get<std::string_view>(col_indices[c]));
                        ++actual_rows;
                    } while (actual_rows < batch_rows && next_row(reader));
                }

                // Trim buffers to actual rows if needed
                if (actual_rows < batch_rows) {
                    for (size_t c = 0; c < out_cols; ++c) {
                        if (col_types[c] != bcsv::ColumnType::STRING)
                            numeric_bufs[c].resize(actual_rows * buffer_item_size(col_types[c]));
                    }
                }

                batches.append(build_arrow_record_batch(pa, out_cols, col_names, col_types, actual_rows, numeric_bufs, string_bufs));
                rows_read += actual_rows;
            }
            reader.close();

            // Return a pyarrow.Table from chunks
            return finish(pa.attr("Table").attr("from_batches")(batches));
        } else {
            // Full read: single RecordBatch
            size_t capacity = total_rows;
            std::vector<std::vector<uint8_t>> numeric_bufs(out_cols);
            std::vector<ArrowStrings> string_bufs(out_cols);
            for (size_t c = 0; c < out_cols; ++c) {
                if (col_types[c] == bcsv::ColumnType::STRING)
                    string_bufs[c].reserve(capacity);
                else
                    numeric_bufs[c].resize(capacity * buffer_item_size(col_types[c]));
            }

            // Bucket the numeric columns by type once (see ColumnFillPlan).
            // Rebuilt when the buffers grow, since that moves them.
            ColumnFillPlan plan;
            std::vector<size_t> str_cols;
            auto build_plan = [&]() {
                plan = ColumnFillPlan{};
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] != bcsv::ColumnType::STRING)
                        plan.add(col_types[c], col_indices[c], numeric_bufs[c].data());
                }
            };
            for (size_t c = 0; c < out_cols; ++c) {
                if (col_types[c] == bcsv::ColumnType::STRING)
                    str_cols.push_back(c);
            }
            build_plan();

            // More rows than the footer said: buffers twice the size.
            auto grow = [&]() {
                capacity = std::max<size_t>(2 * capacity, 1024);
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] != bcsv::ColumnType::STRING)
                        numeric_bufs[c].resize(capacity * buffer_item_size(col_types[c]));
                }
                build_plan();
            };

            size_t row_idx = 0;
            {
                nb::gil_scoped_release release;
                while (next_row(reader)) {
                    if (row_idx == capacity) [[unlikely]] grow();
                    const auto& row = reader.row();
                    fill_row_grouped(plan, row, row_idx);
                    for (size_t c : str_cols)
                        string_bufs[c].push(row.template get<std::string_view>(col_indices[c]));
                    ++row_idx;
                }
                reader.close();
            }

            // Use the rows actually read, not the footer's count
            if (row_idx < capacity) {
                for (size_t c = 0; c < out_cols; ++c) {
                    if (col_types[c] != bcsv::ColumnType::STRING)
                        numeric_bufs[c].resize(row_idx * buffer_item_size(col_types[c]));
                }
            }

            nb::object batch = build_arrow_record_batch(pa, out_cols, col_names, col_types, row_idx, numeric_bufs, string_bufs);
            return finish(pa.attr("Table").attr("from_batches")(nb::make_tuple(batch)));
        } }, nb::arg("filename"), nb::arg("columns") = nb::none(), nb::arg("chunk_size") = 0, nb::kw_only(), nb::arg("dictionary") = false, "Read a BCSV file into a pyarrow.Table via Arrow C Data Interface (zero-copy).\n"
        "Set chunk_size > 0 for chunked reading (returns Table from multiple batches).\n"
        "dictionary=True returns string columns dictionary-encoded.");

    // ── Arrow C Data Interface: write_from_arrow ───────────────────────

    m.def("write_from_arrow", [](nb::object table, nb::object filename, const std::string& row_codec, size_t compression_level, bcsv::FileFlags flags, const std::optional<std::string>& null_policy, const std::optional<nb::dict>& metadata, std::optional<uint64_t> creation_time) {
        // The argument order of 1.5, told apart by type: no table is a str.
        if (nb::isinstance<nb::str>(table)) {
            if (PyErr_WarnEx(PyExc_DeprecationWarning, "write_from_arrow(filename, table) is deprecated; "
                             "use write_from_arrow(table, filename)", 1) != 0)
                throw nb::python_error();
            std::swap(table, filename);
        }
        std::string path;
        if (!nb::try_cast(filename, path))
            throw nb::type_error("write_from_arrow: filename must be a str");

        // Import pyarrow
        nb::object pa;
        try {
            pa = nb::module_::import_("pyarrow");
        } catch (...) {
            throw std::runtime_error(
                "pyarrow is required for Arrow interop. Install it with: pip install pyarrow");
        }

        // Get schema from the table
        nb::object schema = table.attr("schema");
        int64_t num_cols = nb::cast<int64_t>(table.attr("num_columns"));
        int64_t num_rows = nb::cast<int64_t>(table.attr("num_rows"));

        if (num_cols == 0)
            throw std::runtime_error("Cannot write file with empty schema");

        // Build BCSV layout from Arrow schema
        bcsv::Layout layout;
        std::vector<bcsv::ColumnType> col_types(num_cols);
        std::vector<std::string> col_names(num_cols);

        for (int64_t i = 0; i < num_cols; ++i) {
            nb::object field = schema.attr("field")(i);
            col_names[i] = nb::cast<std::string>(field.attr("name"));
            nb::object arrow_type = field.attr("type");
            std::string type_str = nb::cast<std::string>(nb::str(arrow_type));

            // Map Arrow types to BCSV types
            if (type_str == "bool") col_types[i] = bcsv::ColumnType::BOOL;
            else if (type_str == "int8") col_types[i] = bcsv::ColumnType::INT8;
            else if (type_str == "int16") col_types[i] = bcsv::ColumnType::INT16;
            else if (type_str == "int32") col_types[i] = bcsv::ColumnType::INT32;
            else if (type_str == "int64") col_types[i] = bcsv::ColumnType::INT64;
            else if (type_str == "uint8") col_types[i] = bcsv::ColumnType::UINT8;
            else if (type_str == "uint16") col_types[i] = bcsv::ColumnType::UINT16;
            else if (type_str == "uint32") col_types[i] = bcsv::ColumnType::UINT32;
            else if (type_str == "uint64") col_types[i] = bcsv::ColumnType::UINT64;
            else if (type_str == "float") col_types[i] = bcsv::ColumnType::FLOAT;
            else if (type_str == "double") col_types[i] = bcsv::ColumnType::DOUBLE;
            else if (type_str == "halffloat") col_types[i] = bcsv::ColumnType::FLOAT16;
            else if (type_str == "string" || type_str == "utf8" ||
                     type_str == "large_string" || type_str == "large_utf8")
                col_types[i] = bcsv::ColumnType::STRING;
            else
                throw std::runtime_error("Unsupported Arrow type '" + type_str +
                                         "' for column '" + col_names[i] + "'");

            layout.addColumn({col_names[i], col_types[i]});
        }

        // Without a policy, nulls are left to the conversion below: refused in
        // integer and bool columns, NaN and "" in float and string columns.
        if (null_policy)      // parquet_to_bcsv()'s rules, so they exist once
            table = nb::module_::import_("pybcsv.parquet_utils")
                        .attr("_apply_null_policy")(table, 0, *null_policy)[nb::int_(0)];

        // Convert Arrow columns to numpy/Python data via pyarrow
        // For numeric columns, use .to_numpy(zero_copy_only=False)
        // For string columns, use .to_pylist()
        std::vector<const void*> bufs(num_cols, nullptr);
        std::vector<nb::object> owned_arrays(num_cols);
        std::vector<std::vector<std::string>> string_cols(num_cols);
        std::vector<bool> is_string(num_cols, false);

        auto np = nb::module_::import_("numpy");

        for (int64_t c = 0; c < num_cols; ++c) {
            nb::object col = table.attr("column")(c);
            if (col_types[c] == bcsv::ColumnType::STRING) {
                is_string[c] = true;
                nb::list pylist = nb::cast<nb::list>(col.attr("to_pylist")());
                string_cols[c].reserve(num_rows);
                for (size_t i = 0; i < static_cast<size_t>(num_rows); ++i) {
                    nb::handle item = pylist[i];
                    if (item.is_none())
                        string_cols[c].emplace_back("");
                    else
                        string_cols[c].emplace_back(nb::cast<std::string>(item));
                }
            } else {
                owned_arrays[c] = arrow_to_column_array(np, col, col_types[c], col_names[c]);
                bufs[c] = reinterpret_cast<const void*>(
                    nb::cast<intptr_t>(owned_arrays[c].attr("ctypes").attr("data")));
            }
        }

        // Write via shared helper
        write_columnar_core(layout, row_codec, path,
                            static_cast<size_t>(num_rows),
                            static_cast<size_t>(num_cols),
                            bufs, string_cols, is_string, col_types,
                             compression_level, flags, to_metadata(metadata), creation_time); }, nb::arg("table"), nb::arg("filename"), nb::arg("row_codec") = "delta", nb::arg("compression_level") = bcsv::DEFAULT_COMPRESSION_LEVEL, nb::arg("flags") = DEFAULT_FILE_FLAGS, nb::arg("null_policy") = nb::none(), nb::kw_only(), nb::arg("metadata") = nb::none(), nb::arg("creation_time") = nb::none(), "Write a pyarrow Table/RecordBatch to a BCSV file.\n"
        "null_policy: 'reject', 'nan' or 'zero' as in parquet_to_bcsv(). None: nulls are refused in\n"
        "integer and bool columns, and written as NaN and \"\" in float and string columns.");

    // ── convert_file ───────────────────────────────────────────────────

    m.def("convert_file", [](const std::filesystem::path& src, const std::filesystem::path& dst, const std::string& to,
                             const std::optional<std::string>& row_codec, const std::optional<std::string>& file_codec,
                             std::optional<int> compression_level, std::optional<int> block_size_kb,
                             const std::optional<nb::dict>& metadata, const std::optional<nb::dict>& footer_metadata,
                             bool drop_metadata, bool widen_small_floats, bool salvage, bool overwrite,
                             std::optional<uint64_t> creation_time) {
            bcsv::ConvertOptions options;
            if (to == "1.5") options.target = bcsv::FormatTarget::V1_5;
            else if (to != "1.6") throw nb::value_error(("to must be \"1.6\" or \"1.5\", not \"" + to + "\"").c_str());
            options.row_codec          = row_codec.value_or("");
            options.file_codec         = file_codec.value_or("");
            options.compression_level  = compression_level;
            options.block_size_kb      = block_size_kb;
            if (metadata) options.header_metadata = to_metadata(metadata);
            if (footer_metadata) options.footer_metadata = to_metadata(footer_metadata);
            options.drop_metadata      = drop_metadata;
            options.widen_small_floats = widen_small_floats;
            options.salvage            = salvage;
            options.overwrite          = overwrite;
            options.creation_time      = creation_time;

            bcsv::ConvertReport report;
            {
                nb::gil_scoped_release release;
                report = bcsv::convertFile(src, dst, options);
            }
            nb::dict result;
            result["rows"]           = report.rows;
            result["packets_copied"] = report.packets_copied;
            result["changes"]        = report.changes;
            return result;
        }, nb::arg("src"), nb::arg("dst"), nb::kw_only(), nb::arg("to") = "1.6",
        nb::arg("row_codec") = nb::none(), nb::arg("file_codec") = nb::none(),
        nb::arg("compression_level") = nb::none(), nb::arg("block_size_kb") = nb::none(),
        nb::arg("metadata") = nb::none(), nb::arg("footer_metadata") = nb::none(),
        nb::arg("drop_metadata") = false, nb::arg("widen_small_floats") = false,
        nb::arg("salvage") = false, nb::arg("overwrite") = false, nb::arg("creation_time") = nb::none(),
        "Write a BCSV file of any readable version again, as a file of 1.6 or, with to=\"1.5\", as one that\n"
        "every program of bcsv 1.5 can read. metadata and footer_metadata are merged into those of the input;\n"
        "drop_metadata leaves those of the input out. Returns {'rows', 'packets_copied', 'changes'}.");
}
