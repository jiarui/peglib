// FileSource: the paged, double-buffered file reader behind streaming parses.
// Ported from the v1 file_source_test.cpp (the reader itself is unchanged).
#include "doctest.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "support.hpp"

namespace
{

std::string license_path()
{
    return std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";
}

std::string read_all(const std::string& path)
{
    // Binary mode: do not translate CRLF on Windows. FileSource opens with
    // "rb" for byte-accurate seeking, so the reference reader must see the
    // same raw bytes or comparisons desync at every newline.
    std::ifstream fs(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(fs), std::istreambuf_iterator<char>()};
}

} // namespace

TEST_CASE("filesource-reads-file-consistently-with-ifstream")
{
    auto ctx = peg::from_file<char>(license_path());
    const std::string expected = read_all(license_path());

    auto expected_it = expected.begin();
    while (!ctx.ended()) {
        CHECK(ctx.current() == *expected_it);
        ++expected_it;
        ctx.next();
    }
    CHECK(expected_it == expected.end());
}

TEST_CASE("filesource-begin-and-end-iterate-full-file")
{
    peg::FileSource<char, 4096> fs{license_path()};

    std::size_t count = 0;
    for (auto it = fs.begin(); it != fs.end(); ++it) {
        ++count;
    }
    CHECK(count > 0);
    CHECK(count == std::filesystem::file_size(license_path()));
}

TEST_CASE("filesource-iterator-comparisons-consistent")
{
    peg::FileSource<char, 4096> fs{license_path()};

    auto a = fs.begin();
    auto b = fs.begin();
    auto c = fs.end();

    CHECK(a == b);
    CHECK_FALSE(a != b);
    CHECK(a < c);
    CHECK(a <= c);
    CHECK(c > a);
    CHECK(c >= a);
    CHECK_FALSE(a >= c);
}

// Force cache misses + rewinds with a small buffer. The PEG engine routinely
// rewinds (backtracking, lookahead, predicates), so the FileSource must
// re-fetch pages that have already been evicted or that predate the current
// buffer window.
TEST_CASE("filesource-tiny-buffer-exercises-cache-miss-and-rewind")
{
    const std::string expected = read_all(license_path());
    REQUIRE(expected.size() > 64);

    // 8-element buffer: the 11 KB LICENSE file spans many pages.
    peg::FileSource<char, 8> fs{license_path()};
    const auto end = fs.end();

    // Walk forward to the middle of the file, reading every element.
    auto it = fs.begin();
    for (std::size_t i = 0; i < expected.size() / 2; ++i) {
        REQUIRE(it != end);
        CHECK(*it == expected[i]);
        ++it;
    }

    // Rewind to element 0 - this page was evicted long ago (cache miss path).
    auto back = fs.begin();
    CHECK(*back == expected[0]);

    // Forward jump well past the current window (forces read_to into buf[0]).
    peg::FileSource<char, 8>::iterator jump = fs.begin();
    const std::size_t jump_target = expected.size() - 4;
    for (std::size_t i = 0; i < jump_target; ++i) {
        REQUIRE(jump != end);
        ++jump;
    }
    CHECK(*jump == expected[jump_target]);

    // Walk the remaining elements to the end.
    for (std::size_t i = jump_target; i < expected.size(); ++i) {
        REQUIRE(jump != end);
        CHECK(*jump == expected[i]);
        ++jump;
    }
    CHECK(jump == end);
}

// Re-reading a position after a rewind must return the same element (the
// page re-read after eviction is consistent). This is the exact access
// pattern of predicates and sequence rollback.
TEST_CASE("filesource-reread-after-eviction-is-stable")
{
    const std::string expected = read_all(license_path());

    peg::FileSource<char, 16> fs{license_path()};

    // Read element 0, then walk far enough to evict page 0, then re-read
    // element 0 - the values must match.
    auto first = fs.begin();
    const char v0a = *first;
    CHECK(v0a == expected[0]);

    auto it = fs.begin();
    for (std::size_t i = 0; i < 64 && it != fs.end(); ++i)
        ++it;

    auto first_again = fs.begin();
    const char v0b = *first_again;
    CHECK(v0b == expected[0]);
    CHECK(v0a == v0b);
}

TEST_CASE("filesource-missing-file-throws")
{
    CHECK_THROWS_AS((peg::FileSource<char, 64>("no/such/file.tmp")), std::runtime_error);
}

TEST_CASE("filesource-moves-into-a-context")
{
    peg::FileSource<char, 64> fs{license_path()};
    const std::size_t size = fs.size();
    peg::Context ctx{std::move(fs)};
    CHECK(ctx.input_size() == size);
    CHECK_FALSE(ctx.ended());
    // The moved-from source is closed and does not double-close the file.
}
