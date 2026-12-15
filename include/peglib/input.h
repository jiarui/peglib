// Input sources.
//
//   Span       : offset pair describing a match ([start, end), in elements)
//   FileSource : streaming, double-buffered file-backed source
//   SpanSource / FileSourceSource : adapters behind InputSourceBase
//
// Ported from v1 (FileSource.h + InputSource.h); Span moved here from Context.
// The paged reader and its backtrack-floor eviction (release_before) are the same
// code; the positioning is not: positions are 64-bit offsets.
#pragma once
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace peg
{

// Offset pair describing a match. start/end mirror TreeNode::start/end;
// the unit is the Context's element type (bytes for char input, token
// indices for token input).
struct Span
{
    std::size_t start{};
    std::size_t end{};
};

// Streaming, double-buffered file-backed input source.
//
// PageSize is a compile-time constant: each of the two buffers is a
// fixed-size std::array<value_type, PageSize> (no per-page heap allocation),
// making FileSource suitable for embedded/freestanding use.
//
// All internal sizes are in ITEMS (number of value_type elements), not bytes.
//
// Thread safety: NOT thread-safe - buffer cache is mutable and mutated by
// const-looking accessors (re-fill on cache miss); concurrent reads race.
//
// Large files: positions are 64-bit offsets, fseek and ftell where long has
// 64 bits (LP64) and the CRT's _fseeki64 and _ftelli64 on Windows, where it
// has 32: a file of any size is read on 64-bit platforms. Where long has 32
// bits outside Windows (a 32-bit POSIX build), a page of a file beyond 2 GiB
// cannot be read.
//
// What is refused, when the file is opened: a file that does not open
// (std::runtime_error); one that is not a regular file, a directory or a
// pipe (the error of std::filesystem::file_size); and one whose first two
// pages do not read (std::runtime_error), where a short read at the end of a
// file is not an error.
template<typename value_type_, std::size_t PageSize>
struct FileSource
{
    static_assert(PageSize > 0, "FileSource PageSize must be positive");

    // Binary mode is mandatory on Windows (text mode translates CRLF -> LF,
    // breaking buffer offset accounting).
    explicit FileSource(const std::string& path) : m_current_buf{0}
    {
        // fopen is what a file is opened with in standard C++, and it is
        // right here. MSVC's CRT reports it as unsafe (C4996, an error under
        // /WX) unless _CRT_SECURE_NO_WARNINGS is defined, and a consumer that
        // copies these headers does not get that from anywhere. So the
        // warning is turned off around this call alone. Clang for Windows
        // (clang-cl defines _MSC_VER) reports the same function as
        // -Wdeprecated-declarations, and honours the pragma.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
        m_fp = std::fopen(path.c_str(), "rb");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
        if (m_fp == nullptr) {
            throw std::runtime_error("FileSource: failed to open '" + path + "'");
        }
        try {
            const std::size_t file_bytes = std::filesystem::file_size(path);
            m_filesize = file_bytes / sizeof(value_type);

            const std::size_t n0 = m_bufs[0].read(m_fp, PageSize);
            if (n0 == PageSize) {
                m_bufs[1].read(m_fp, PageSize);
            }
            // A failed read is not a file that ends here. A short read at
            // the end of a file is not an error.
            if (std::ferror(m_fp)) {
                throw std::runtime_error("FileSource: failed to read '" + path + "'");
            }
        } catch (...) {
            std::fclose(m_fp);
            m_fp = nullptr;
            throw;
        }
    }

    FileSource(const FileSource&) = delete;
    FileSource& operator=(const FileSource&) = delete;

    FileSource(FileSource&& rhs) noexcept
        : m_filesize{rhs.m_filesize}, m_current_buf{rhs.m_current_buf}, m_fp{rhs.m_fp}
    {
        m_bufs[0] = std::move(rhs.m_bufs[0]);
        m_bufs[1] = std::move(rhs.m_bufs[1]);
        rhs.m_fp = nullptr;
        rhs.m_filesize = 0;
        rhs.m_current_buf = 0;
    }

    FileSource& operator=(FileSource&&) = delete;

    ~FileSource()
    {
        if (m_fp) {
            std::fclose(m_fp);
        }
    }

    using value_type = value_type_;

    struct iterator;

    // Item at position `i`. Calling with `i >= end()` is undefined.
    const value_type& get(iterator i) const
    {
        assert(i.m_pos < m_filesize && "FileSource::get: position out of range");
        if (m_bufs[m_current_buf].in(i)) {
            return m_bufs[m_current_buf].get_unchecked(i);
        }
        const int other = m_current_buf ^ 1;
        if (m_bufs[other].in(i)) {
            m_current_buf = other;
            return m_bufs[m_current_buf].get_unchecked(i);
        }
        if (!read_to(i.m_pos, 0)) {
            assert(false && "FileSource::get: read_to failed for in-range position");
        }
        m_current_buf = 0;
        return m_bufs[m_current_buf].get_unchecked(i);
    }

    // Release buffer content strictly before `pos`. After release, any
    // iterator with position < pos must not be dereferenced.
    void release_before(iterator pos) { release_before(pos.m_pos); }

    void release_before(std::size_t pos)
    {
        for (auto& buf : m_bufs) {
            if (buf.m_buf_to <= pos) {
                buf.clear();
            }
        }
    }

    struct iterator
    {
        bool operator<(const iterator& rhs) const
        {
            assert(m_freader == rhs.m_freader && "comparing iterators from different FileSource");
            return m_pos < rhs.m_pos;
        }
        bool operator>(const iterator& rhs) const
        {
            assert(m_freader == rhs.m_freader && "comparing iterators from different FileSource");
            return m_pos > rhs.m_pos;
        }
        bool operator<=(const iterator& rhs) const
        {
            assert(m_freader == rhs.m_freader && "comparing iterators from different FileSource");
            return m_pos <= rhs.m_pos;
        }
        bool operator>=(const iterator& rhs) const
        {
            assert(m_freader == rhs.m_freader && "comparing iterators from different FileSource");
            return m_pos >= rhs.m_pos;
        }
        bool operator==(const iterator& rhs) const
        {
            assert(m_freader == rhs.m_freader && "comparing iterators from different FileSource");
            return m_pos == rhs.m_pos;
        }
        bool operator!=(const iterator& rhs) const
        {
            assert(m_freader == rhs.m_freader && "comparing iterators from different FileSource");
            return m_pos != rhs.m_pos;
        }

        iterator& operator++()
        {
            ++m_pos;
            return *this;
        }
        iterator operator++(int)
        {
            iterator tmp = *this;
            ++m_pos;
            return tmp;
        }

        const typename FileSource::value_type& operator*() const { return m_freader->get(*this); }

        std::size_t position() const { return m_pos; }

        friend FileSource;

    protected:
        iterator(const FileSource* f, std::size_t pos) : m_pos{pos}, m_freader{f} {}
        std::size_t m_pos;
        const FileSource* m_freader;
    };

    iterator end() const { return {this, m_filesize}; }
    iterator begin() const { return {this, 0}; }
    iterator seek(std::size_t pos) const { return {this, pos}; }

    const value_type& at(std::size_t pos) const { return get(seek(pos)); }
    std::size_t size() const { return m_filesize; }

protected:
    struct buffer
    {
        buffer() = default;
        buffer(const buffer&) = delete;
        buffer(buffer&&) = default;
        buffer& operator=(const buffer&) = delete;
        buffer& operator=(buffer&&) = default;

        std::size_t read(FILE* fp, std::size_t n_items)
        {
            assert(n_items <= PageSize && "buffer::read: n_items exceeds PageSize");
            const std::int64_t from_bytes = tell_pos(fp);
            if (from_bytes < 0) {
                // No position: nothing read here could be found again.
                clear();
                return 0;
            }
            m_buf_from = static_cast<std::size_t>(from_bytes) / sizeof(value_type);
            const std::size_t read_items =
                std::fread(m_buf.data(), sizeof(value_type), n_items, fp);
            m_valid_count = read_items;
            m_buf_to = m_buf_from + read_items;
            return read_items;
        }

        void clear()
        {
            m_valid_count = 0;
            m_buf_from = 0;
            m_buf_to = 0;
        }

        bool in(iterator i) const { return i.m_pos >= m_buf_from && i.m_pos < m_buf_to; }

        const value_type& get_unchecked(iterator i) const
        {
            return m_buf[i.m_pos - m_buf_from];
        }

        std::array<value_type, PageSize> m_buf;
        std::size_t m_valid_count = 0;
        std::size_t m_buf_from = 0;
        std::size_t m_buf_to = 0;
    };

    std::size_t m_filesize = 0;
    mutable buffer m_bufs[2];
    mutable int m_current_buf = 0;
    FILE* m_fp = nullptr;

    bool read_to(std::size_t item_pos, int index) const
    {
        if (item_pos >= m_filesize) {
            return false;
        }
        const std::size_t buf_pos = item_pos - (item_pos % PageSize);
        if (!seek_to(m_fp, static_cast<std::int64_t>(buf_pos * sizeof(value_type)), SEEK_SET)) {
            return false;
        }
        return m_bufs[index].read(m_fp, PageSize) > 0;
    }

private:
    // The two positioning calls, with 64-bit offsets. On Windows, where long
    // has 32 bits, they are the CRT's _fseeki64 and _ftelli64; elsewhere
    // fseek and ftell, whose long has 64 bits wherever files of that size
    // exist. tell_pos is -1 where the position cannot be read.
    static bool seek_to(FILE* fp, std::int64_t offset, int whence) noexcept
    {
#if defined(_WIN32)
        return ::_fseeki64(fp, offset, whence) == 0;
#else
        return std::fseek(fp, static_cast<long>(offset), whence) == 0;
#endif
    }

    static std::int64_t tell_pos(FILE* fp) noexcept
    {
#if defined(_WIN32)
        return ::_ftelli64(fp);
#else
        return std::ftell(fp);
#endif
    }
};

// Type-erased input interface. Context holds a unique_ptr<InputSourceBase<CharT>>
// so a single Context can drive either a contiguous in-memory buffer
// (SpanSource) or a paged file reader (FileSourceSource).
//
// SpanSource exposes a raw pointer that Context caches; when non-null, the
// per-element hot path (Context::current / Context::at) indexes it with zero
// virtual dispatch. FileSourceSource leaves it null.
template<typename CharT>
struct InputSourceBase
{
    virtual ~InputSourceBase() = default;
    virtual const CharT& at(std::size_t offset) const = 0;
    virtual std::size_t size() const = 0;

    // Default no-op (contiguous sources have nothing to evict); FileSourceSource
    // overrides to drop pages strictly before `offset` on a floor advance.
    virtual void release_before(std::size_t /*offset*/) {}

    // Slice [offset, offset+count). Constrained to integral CharT:
    // basic_string<CharT> is ill-formed for non-trivially-copyable CharT, so
    // token-level grammars have no slicing API (read payloads via ctx.at).
    std::basic_string<CharT> slice(std::size_t offset, std::size_t count) const
        requires std::is_integral_v<CharT>
    {
        if (m_contiguous_data != nullptr) {
            return std::basic_string<CharT>{m_contiguous_data + offset, count};
        }
        std::basic_string<CharT> out;
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.push_back(this->at(offset + i));
        }
        return out;
    }

    // Raw pointer to contiguous storage, or nullptr if the source is paged.
    const CharT* contiguous_data() const noexcept { return m_contiguous_data; }

protected:
    const CharT* m_contiguous_data = nullptr;
};

// Adapter for contiguous in-memory ranges (std::string, std::vector, span).
// Non-owning: caller must keep the original range alive.
template<typename CharT>
struct SpanSource : InputSourceBase<CharT>
{
    SpanSource(const CharT* data, std::size_t size) : m_data{data}, m_size{size}
    {
        this->m_contiguous_data = data;
    }

    const CharT& at(std::size_t offset) const override { return m_data[offset]; }
    std::size_t size() const override { return m_size; }

private:
    const CharT* m_data;
    std::size_t m_size;
};

// Adapter for FileSource. Owns the FileSource by move; forwards floor-driven
// eviction via release_before.
template<typename CharT, std::size_t PageSize>
struct FileSourceSource : InputSourceBase<CharT>
{
    explicit FileSourceSource(FileSource<CharT, PageSize>&& fs) : m_fs{std::move(fs)} {}

    const CharT& at(std::size_t offset) const override { return m_fs.at(offset); }
    std::size_t size() const override { return m_fs.size(); }

    void release_before(std::size_t offset) override { m_fs.release_before(offset); }

    // Exposed for SourceMap, which walks the file directly.
    const FileSource<CharT, PageSize>& file_source() const noexcept { return m_fs; }

private:
    FileSource<CharT, PageSize> m_fs;
};

} // namespace peg
