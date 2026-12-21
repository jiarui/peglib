// SourceMap-backed Diagnostic formatting, separate from parser diagnostics.
#pragma once
#include "peglib/diagnostic.h"
#include "peglib/sourcemap.h"

#include <sstream>
#include <string>
#include <string_view>

namespace peg
{

inline std::string Diagnostic::format(const SourceMap& map_, std::string_view filename_) const
{
    auto loc_ = map_.locate(m_pos);
    std::ostringstream oss_;
    oss_ << filename_ << ':' << loc_.line << ':' << loc_.column << ": error: ";
    if (m_expected.empty()) {
        oss_ << "unexpected input";
    } else {
        oss_ << "expected ";
        const std::size_t n_ = m_expected.size();
        std::size_t i_ = 0;
        for (const auto& item_ : m_expected) {
            if (i_ > 0) {
                oss_ << (i_ + 1 == n_ ? " or " : ", ");
            }
            oss_ << item_.text;
            ++i_;
        }
    }
    return oss_.str();
}

} // namespace peg
