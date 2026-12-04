// SourceMap: element offset <-> (line, column) mapping.
// Construction is O(n) prescan; locate() / offset_of() are O(log L).
// Line endings: \n terminates a line; a preceding \r is part of the
// terminator. Lone \r is not a line ending.
//
// Ported from v1 with one fix: offset_of(line, 0) used to underflow
// (column - 1 on a 0-based column) and return a wrapped offset; it now
// returns npos, like an out-of-range line.
#pragma once
#include "peglib/input.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace peg
{

struct SourceLocation
{
    std::size_t offset = 0;
    std::size_t line = 1;   // 1-based
    std::size_t column = 1; // 1-based, counts bytes
};

struct SourceRange
{
    SourceLocation start;
    SourceLocation end;
};

class SourceMap
{
public:
    // Non-owning: caller must keep `source` alive while line_view() is used.
    explicit SourceMap(std::string_view source_) : m_contiguous{source_} { prescan(); }

    // The FileSource must outlive this SourceMap. PageSize is deduced; the
    // source is held type-erased so SourceMap stays non-templated.
    template<std::size_t PageSize>
    explicit SourceMap(const FileSource<char, PageSize>& source)
        : m_file_source{&source}, m_file_size{&SourceMap::impl_size<FileSource<char, PageSize>>},
          m_file_at{&SourceMap::impl_at<FileSource<char, PageSize>>}
    {
        prescan_file();
    }

    SourceMap(const SourceMap&) = default;
    SourceMap(SourceMap&&) noexcept = default;
    SourceMap& operator=(const SourceMap&) = default;
    SourceMap& operator=(SourceMap&&) noexcept = default;

    // Offsets past EOF stay on the last line; column reflects the raw
    // (unclamped) offset.
    [[nodiscard]] SourceLocation locate(std::size_t offset_) const noexcept
    {
        auto it_ = std::upper_bound(m_line_starts.begin(), m_line_starts.end(), offset_);
        std::size_t line_idx_ = static_cast<std::size_t>(it_ - m_line_starts.begin()) - 1;
        std::size_t line_start_ = m_line_starts[line_idx_];
        std::size_t col_ = offset_ - line_start_ + 1;
        std::size_t line_ = line_idx_ + 1;
        return SourceLocation{.offset = offset_, .line = line_, .column = col_};
    }

    // Returns npos if line is out of range or column is 0. Both args are
    // 1-based. A column past the end of the line is allowed (it yields the
    // offset, past the content).
    [[nodiscard]] std::size_t offset_of(std::size_t line_, std::size_t column_) const noexcept
    {
        if (line_ == 0 || line_ > m_line_starts.size() || column_ == 0) {
            return npos;
        }
        std::size_t line_start_ = m_line_starts[line_ - 1];
        return line_start_ + (column_ - 1);
    }

    // Contiguous-source only.
    [[nodiscard]] std::string_view line_view(std::size_t line_) const
    {
        assert(m_file_source == nullptr && "line_view requires a contiguous SourceMap");
        if (line_ == 0 || line_ > m_line_starts.size()) {
            return {};
        }
        std::size_t start_ = m_line_starts[line_ - 1];
        std::size_t end_;
        if (line_ < m_line_starts.size()) {
            end_ = m_line_starts[line_] - 1; // skip \n
            if (end_ > start_ && m_contiguous[end_ - 1] == '\r') {
                --end_; // skip \r in \r\n
            }
        } else {
            end_ = m_contiguous.size();
            if (end_ > start_ && m_contiguous[end_ - 1] == '\r') {
                --end_;
            }
        }
        return m_contiguous.substr(start_, end_ - start_);
    }

    // Works for both contiguous and FileSource-backed maps (latter re-reads
    // the line from disk).
    [[nodiscard]] std::string line_content(std::size_t line_) const
    {
        if (line_ == 0 || line_ > m_line_starts.size()) {
            return {};
        }
        if (m_file_source == nullptr) {
            return std::string{line_view(line_)};
        }
        std::size_t start_ = m_line_starts[line_ - 1];
        std::size_t end_;
        std::size_t source_size_ = m_file_size(m_file_source);
        if (line_ < m_line_starts.size()) {
            end_ = m_line_starts[line_] - 1;
            if (end_ > start_ && m_file_at(m_file_source, end_ - 1) == '\r') {
                --end_;
            }
        } else {
            end_ = source_size_;
            if (end_ > start_ && m_file_at(m_file_source, end_ - 1) == '\r') {
                --end_;
            }
        }
        std::string result_;
        result_.reserve(end_ - start_);
        for (std::size_t i_ = start_; i_ < end_; ++i_) {
            result_.push_back(m_file_at(m_file_source, i_));
        }
        return result_;
    }

    [[nodiscard]] std::size_t num_lines() const noexcept { return m_line_starts.size(); }
    [[nodiscard]] std::string_view source_view() const noexcept { return m_contiguous; }

    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

private:
    void prescan()
    {
        m_line_starts.clear();
        m_line_starts.push_back(0);
        for (std::size_t i_ = 0; i_ < m_contiguous.size(); ++i_) {
            if (m_contiguous[i_] == '\n') {
                m_line_starts.push_back(i_ + 1);
            }
        }
    }

    void prescan_file()
    {
        m_line_starts.clear();
        m_line_starts.push_back(0);
        std::size_t end_pos_ = m_file_size(m_file_source);
        for (std::size_t i_ = 0; i_ < end_pos_; ++i_) {
            char c_ = m_file_at(m_file_source, i_);
            if (c_ == '\n') {
                m_line_starts.push_back(i_ + 1);
            }
        }
    }

    // Type-erased FileSource accessors (PageSize varies; SourceMap is non-templated).
    template<typename Fs>
    static std::size_t impl_size(const void* p)
    {
        return static_cast<const Fs*>(p)->size();
    }
    template<typename Fs>
    static char impl_at(const void* p, std::size_t i)
    {
        return static_cast<const Fs*>(p)->at(i);
    }

    using size_fn_t = std::size_t (*)(const void*);
    using at_fn_t = char (*)(const void*, std::size_t);

    std::vector<std::size_t> m_line_starts;
    std::string_view m_contiguous;
    const void* m_file_source{};
    size_fn_t m_file_size{};
    at_fn_t m_file_at{};
};

} // namespace peg
