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
 * @file pipe_buffer.h
 * @brief Lets Reader and Writer use streams that cannot seek: pipes, sockets, standard input and output.
 *
 * Why it is done this way: docs/adr/0019-pipes.md.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ios>
#include <istream>
#include <limits>
#include <streambuf>
#include <vector>

namespace bcsv::detail {

    /**
     * @brief Reads a source from front to back, and keeps what the file codecs may want to read again.
     *
     * The codecs look back only to a position that they asked for with tellg(), which they do once per packet,
     * and after the end of the data. So everything from the last tellg() on is kept: one packet. Without one (a stream file
     * has no packets) it is as much as the largest read so far, which is one row.
     *
     * Seeking to the end reads on to it. To ask how much is left without waiting for it, use bytesLeft().
     */
    class PipeReadBuffer final : public std::streambuf {
    public:
        static constexpr uint64_t UNKNOWN = std::numeric_limits<uint64_t>::max();

        explicit PipeReadBuffer(std::streambuf& source) : source_(source), data_(BLOCK) { setg(data_.data(), data_.data(), data_.data()); }

        /// Number of bytes to the end, or UNKNOWN until that was reached.
        uint64_t bytesLeft() const { return ended_ ? static_cast<uint64_t>(egptr() - gptr()) : UNKNOWN; }

    protected:
        int_type underflow() override { return gptr() < egptr() || readMore() ? traits_type::to_int_type(*gptr()) : traits_type::eof(); }

        std::streamsize xsgetn(char* to, std::streamsize count) override {
            if (kept_from_ == UNKNOWN) look_back_ = std::max(look_back_, static_cast<size_t>(count) + MIN_LOOK_BACK);
            std::streamsize copied = 0;
            while (copied < count && (gptr() < egptr() || readMore())) {
                const auto size = std::min<std::streamsize>(count - copied, egptr() - gptr());
                std::memcpy(to + copied, gptr(), static_cast<size_t>(size));
                setg(eback(), gptr() + size, egptr());
                copied += size;
            }
            return copied;
        }

        pos_type seekoff(off_type offset, std::ios_base::seekdir from, std::ios_base::openmode which) override {
            if (from == std::ios_base::end) {
                while (!ended_ && static_cast<size_t>(egptr() - gptr()) < MAX_KEPT && readMore()) {}
                if (!ended_) return pos_type(off_type(-1));
                return seekpos(pos_type(static_cast<off_type>(start_) + (egptr() - eback()) + offset), which);
            }
            const auto position = static_cast<off_type>(start_) + (gptr() - eback());
            if (from == std::ios_base::cur && offset == 0) {   // tellg()
                kept_from_ = static_cast<uint64_t>(position);
                return pos_type(position);
            }
            return seekpos(pos_type(from == std::ios_base::cur ? position + offset : offset), which);
        }

        pos_type seekpos(pos_type position, std::ios_base::openmode) override {
            const auto target = static_cast<off_type>(position) - static_cast<off_type>(start_);
            if (target < 0 || target > egptr() - eback()) return pos_type(off_type(-1));
            setg(eback(), eback() + target, egptr());
            return position;
        }

    private:
        static constexpr size_t BLOCK = 64 * 1024;
        static constexpr size_t MIN_LOOK_BACK = 64;          // of a row: its length and its checksum
        static constexpr size_t MAX_KEPT = size_t{1} << 30;  // what follows damage is not read into the memory without end

        /// Appends what the source has, at least one byte. False at its end.
        bool readMore() {
            if (ended_) return false;
            const auto position = static_cast<size_t>(gptr() - eback());
            auto held = static_cast<size_t>(egptr() - eback());
            if (held == data_.size()) {
                size_t drop = position - std::min(position, look_back_);
                if (kept_from_ != UNKNOWN) drop = static_cast<size_t>(std::min<uint64_t>(position, kept_from_ - start_));
                if (drop < data_.size() / 2) data_.resize(data_.size() * 2);
                std::memmove(data_.data(), data_.data() + drop, held - drop);
                start_ += drop;
                held -= drop;
                setg(data_.data(), data_.data() + (position - drop), data_.data() + held);
            }
            // sgetc() waits for data, and in_avail() tells how much of it came: a live source is read without delay.
            std::streamsize count = 0;
            if (!traits_type::eq_int_type(source_.sgetc(), traits_type::eof())) {
                count = std::clamp<std::streamsize>(source_.in_avail(), 1, static_cast<std::streamsize>(data_.size() - held));
                count = source_.sgetn(data_.data() + held, count);
            }
            ended_ = count <= 0;
            if (!ended_) setg(eback(), gptr(), egptr() + count);
            return !ended_;
        }

        std::streambuf&   source_;
        std::vector<char> data_;                 // what is held, from eback() to egptr()
        uint64_t          start_ = 0;            // position of eback() in the source
        uint64_t          kept_from_ = UNKNOWN;  // the position that tellg() returned last
        size_t            look_back_ = MIN_LOOK_BACK;
        bool              ended_ = false;
    };

    /// Number of bytes from the position of the stream to its end. Of a pipe UINT64_MAX, until that was reached.
    inline uint64_t bytesLeft(std::istream& stream) {
        if (const auto* pipe = dynamic_cast<const PipeReadBuffer*>(stream.rdbuf())) return pipe->bytesLeft();
        const auto position = stream.tellg();
        stream.seekg(0, std::ios::end);
        const auto end = stream.tellg();
        stream.seekg(position);
        return stream.good() ? static_cast<uint64_t>(end - position) : 0;
    }

    /// Passes everything on to another buffer and knows how much that was: tellp() is the position in the file that is
    /// written, whatever the sink is and was used for before.
    class PipeWriteBuffer final : public std::streambuf {
    public:
        explicit PipeWriteBuffer(std::streambuf& sink) : sink_(sink) {}

    protected:
        int_type overflow(int_type c) override {
            if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
            const char byte = traits_type::to_char_type(c);
            return xsputn(&byte, 1) == 1 ? c : traits_type::eof();
        }
        std::streamsize xsputn(const char* from, std::streamsize count) override {
            const std::streamsize written = sink_.sputn(from, count);
            count_ += written;
            return written;
        }
        pos_type seekoff(off_type offset, std::ios_base::seekdir from, std::ios_base::openmode) override {
            return pos_type(from == std::ios_base::cur && offset == 0 ? count_ : off_type(-1));
        }
        int sync() override { return sink_.pubsync(); }

    private:
        std::streambuf& sink_;
        off_type        count_ = 0;
    };

} // namespace bcsv::detail
