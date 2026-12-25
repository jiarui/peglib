// SourceMap: element offset <-> (line, column) mapping. Ported from the v1
// sourcemap_test.cpp, plus the fix for offset_of(line, 0) (DESIGN.md 4.5).
#include "peglib/file.h"

#include "doctest.h"

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "support.hpp"

TEST_CASE("sourcemap-empty-source")
{
    peg::SourceMap map{std::string_view{""}};
    CHECK(map.num_lines() == 1);
    CHECK(map.locate(0).line == 1);
    CHECK(map.locate(0).column == 1);
    CHECK(map.locate(0).offset == 0);
}

TEST_CASE("sourcemap-single-line")
{
    peg::SourceMap map{std::string_view{"hello"}};
    CHECK(map.num_lines() == 1);

    auto loc = map.locate(0);
    CHECK(loc.line == 1);
    CHECK(loc.column == 1);

    loc = map.locate(4);
    CHECK(loc.line == 1);
    CHECK(loc.column == 5);

    CHECK(map.line_view(1) == "hello");
    CHECK(map.line_content(1) == "hello");
}

TEST_CASE("sourcemap-multi-line-unix")
{
    std::string_view src = "abc\ndef\nghi";
    peg::SourceMap map{src};
    CHECK(map.num_lines() == 3);

    // Line 1: "abc" at offsets 0-2, \n at 3
    CHECK(map.locate(0).line == 1);
    CHECK(map.locate(0).column == 1);
    CHECK(map.locate(2).column == 3);

    // Line 2: "def" at offsets 4-6
    auto loc4 = map.locate(4);
    CHECK(loc4.line == 2);
    CHECK(loc4.column == 1);

    // Line 3: "ghi" at offsets 8-10
    auto loc8 = map.locate(8);
    CHECK(loc8.line == 3);
    CHECK(loc8.column == 1);
    CHECK(map.locate(10).column == 3);

    CHECK(map.line_view(1) == "abc");
    CHECK(map.line_view(2) == "def");
    CHECK(map.line_view(3) == "ghi");
}

TEST_CASE("sourcemap-crlf-line-endings")
{
    std::string_view src = "ab\r\ncd\r\nef";
    peg::SourceMap map{src};
    CHECK(map.num_lines() == 3);

    CHECK(map.locate(0).line == 1);
    CHECK(map.locate(1).column == 2);

    // \r at offset 2 is still on line 1 (column 3)
    CHECK(map.locate(2).line == 1);
    CHECK(map.locate(2).column == 3);

    // Line 2 starts after \n at offset 3, so offset 4 = line 2, col 1
    auto loc4 = map.locate(4);
    CHECK(loc4.line == 2);
    CHECK(loc4.column == 1);

    // line_view must strip both \r and \n
    CHECK(map.line_view(1) == "ab");
    CHECK(map.line_view(2) == "cd");
    CHECK(map.line_view(3) == "ef");

    CHECK(map.line_content(1) == "ab");
    CHECK(map.line_content(2) == "cd");
}

TEST_CASE("sourcemap-trailing-newline")
{
    std::string_view src = "abc\n";
    peg::SourceMap map{src};
    CHECK(map.num_lines() == 2); // line 1: "abc", line 2: "" (empty trailing line)

    CHECK(map.line_view(1) == "abc");
    CHECK(map.line_view(2) == "");

    // Offset 3 is the \n, still on line 1
    CHECK(map.locate(3).line == 1);
    // Offset 4 is past end, clamps to last valid location
    auto eof = map.locate(4);
    CHECK(eof.line == 2);
    CHECK(eof.column == 1);
}

TEST_CASE("sourcemap-offset-roundtrip")
{
    std::string_view src = "line one\nline two\nline three";
    peg::SourceMap map{src};

    for (std::size_t off = 0; off < src.size(); ++off) {
        auto loc = map.locate(off);
        std::size_t back = map.offset_of(loc.line, loc.column);
        CHECK(back == off);
    }
}

TEST_CASE("sourcemap-offset-of-out-of-range")
{
    peg::SourceMap map{std::string_view{"hi\nthere"}};
    CHECK(map.offset_of(0, 1) == peg::SourceMap::npos);  // line 0 doesn't exist
    CHECK(map.offset_of(99, 1) == peg::SourceMap::npos); // line 99 doesn't exist
    // Column past end of line is allowed (returns offset, just past content)
    CHECK(map.offset_of(1, 100) == 99); // clamped by arithmetic
}

TEST_CASE("sourcemap-offset-of-column-zero-is-npos")
{
    // Regression (DESIGN.md 4.5): column 0 used to underflow `column - 1` and
    // wrap around to line_start - 1.
    peg::SourceMap map{std::string_view{"ab\ncd"}};
    CHECK(map.offset_of(1, 0) == peg::SourceMap::npos);
    CHECK(map.offset_of(2, 0) == peg::SourceMap::npos);
    CHECK(map.offset_of(2, 1) == 3);
}

TEST_CASE("sourcemap-filesource-equivalent-to-contiguous")
{
    const std::string license_path = std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";

    // Read the whole file into a string for the contiguous map.
    std::ifstream fs(license_path, std::ios::binary);
    std::string full{std::istreambuf_iterator<char>(fs), std::istreambuf_iterator<char>()};

    peg::SourceMap contiguous{std::string_view{full}};

    // SourceMap needs the raw FileSource for its line prescan (a Context
    // type-erases the source behind InputSourceBase), so construct it here.
    peg::FileSource<char, 4096> fsource{license_path};
    peg::SourceMap filed{fsource};

    CHECK(filed.num_lines() == contiguous.num_lines());

    // A few offsets must map the same way.
    for (std::size_t off :
         {std::size_t{0}, std::size_t{10}, std::size_t{100}, full.size() / 2, full.size() - 1}) {
        auto lc = contiguous.locate(off);
        auto lf = filed.locate(off);
        CHECK(lc.line == lf.line);
        CHECK(lc.column == lf.column);
    }

    // line_content should match for all lines
    for (std::size_t line = 1; line <= contiguous.num_lines(); ++line) {
        CHECK(filed.line_content(line) == contiguous.line_content(line));
    }
}
