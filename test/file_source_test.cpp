// FileSource: the paged, double-buffered file reader behind streaming parses.
// Ported from the v1 file_source_test.cpp. The paging is v1's; the
// positioning is not: positions are 64-bit offsets.
#include "peglib/file.h"

#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "support.hpp"

#if !defined(_WIN32)
#include <unistd.h>
#else
// The three calls that mark a file sparse on Windows, declared here so that
// windows.h's macros stay out of this file.
extern "C" {
__declspec(dllimport) void* __stdcall CreateFileW(const wchar_t* name,
                                                  unsigned long access,
                                                  unsigned long share,
                                                  void* security,
                                                  unsigned long creation,
                                                  unsigned long flags,
                                                  void* template_file);
__declspec(dllimport) int __stdcall DeviceIoControl(void* file,
                                                    unsigned long code,
                                                    void* in_buffer,
                                                    unsigned long in_size,
                                                    void* out_buffer,
                                                    unsigned long out_size,
                                                    unsigned long* returned,
                                                    void* overlapped);
__declspec(dllimport) int __stdcall CloseHandle(void* file);
}
#endif

namespace
{

std::string license_path()
{
    return std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";
}

#if defined(_WIN32)
// NTFS gives a plain file the whole of its size when it is grown. Only a
// sparse file has holes: a range that was never written takes no space.
bool make_sparse(const std::string& path)
{
    constexpr unsigned long generic_write = 0x40000000;
    constexpr unsigned long share_read_write_delete = 0x1 | 0x2 | 0x4;
    constexpr unsigned long open_existing = 3;
    constexpr unsigned long fsctl_set_sparse = 0x000900C4;
    const std::wstring wide{std::filesystem::path(path).c_str()};
    void* file = CreateFileW(
        wide.c_str(), generic_write, share_read_write_delete, nullptr, open_existing, 0, nullptr);
    if (file == reinterpret_cast<void*>(static_cast<std::intptr_t>(-1))) {
        return false;
    }
    unsigned long returned = 0;
    const bool marked =
        DeviceIoControl(file, fsctl_set_sparse, nullptr, 0, nullptr, 0, &returned, nullptr) != 0;
    CloseHandle(file);
    return marked;
}
#endif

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

// A read error on the first pages is refused where it made a shorter file. A
// short read at the end of a file is not one: files that end before, at and
// after each of the first two pages, and past them, are sized and read
// right, against std::filesystem::file_size.
TEST_CASE("filesource-size-and-elements-around-the-page-boundaries")
{
    constexpr std::size_t page = 64;
    constexpr std::size_t sizes[] = {
        0, 1, page - 1, page, page + 1, 2 * page - 1, 2 * page, 2 * page + 1, 5 * page + 7};
    for (const std::size_t bytes : sizes) {
        CAPTURE(bytes);
        std::string content(bytes, ' ');
        for (std::size_t i = 0; i < bytes; ++i) {
            content[i] = static_cast<char>('a' + i % 26);
        }
        const v2test::TmpFile tmp{"filesource_pages.tmp", content};

        peg::FileSource<char, page> fs{tmp.path};
        CHECK(fs.size() == bytes);
        CHECK(fs.size() == std::filesystem::file_size(tmp.path));
        std::size_t i = 0;
        for (auto it = fs.begin(); it != fs.end(); ++it, ++i) {
            CHECK(*it == content[i]);
        }
        CHECK(i == bytes);
    }
}

// Positions are 64-bit offsets: a file of more than 2 GiB is read past that
// mark on Windows too, where long has 32 bits. The file is a small one grown
// to that size, with a tail written beyond the mark. What was added is a
// hole, which takes no space on the filesystems the tests run on (the file
// is marked sparse first on Windows). Where that fails, or the filesystem
// fills the range in anyway, or the size is not that of this build, the case
// says so and stops.
TEST_CASE("filesource-reads-a-file-of-more-than-2-gib")
{
    if (sizeof(std::size_t) < 8) {
        MESSAGE("skipped: the positions of this build are smaller than the file");
        return;
    }
    const std::uintmax_t gib = std::uintmax_t{1} << 30;
    const std::uintmax_t size = 2 * gib + 12345;
    const std::string tail = "written beyond the 2 GiB mark";
    const v2test::TmpFile tmp{"filesource_big.tmp", std::string(64, 'h')};
#if defined(_WIN32)
    if (!make_sparse(tmp.path)) {
        MESSAGE("skipped: the filesystem does not make the file sparse");
        return;
    }
#endif
    std::error_code ec;
    const std::uintmax_t free_before = std::filesystem::space(tmp.path, ec).available;
    REQUIRE_FALSE(ec);
    std::filesystem::resize_file(tmp.path, size, ec);
    if (ec) {
        MESSAGE("skipped: ", ec.message());
        return;
    }
    const std::uintmax_t free_after = std::filesystem::space(tmp.path).available;
    const std::uintmax_t filled = free_before > free_after ? free_before - free_after : 0;
    if (filled > gib) {
        MESSAGE("skipped: the filesystem filled the file in (", filled, " bytes)");
        return;
    }
    {
        std::fstream file{tmp.path, std::ios::binary | std::ios::in | std::ios::out};
        REQUIRE(file.good());
        file.seekp(static_cast<std::streamoff>(size - tail.size()));
        REQUIRE(file.good());
        file.write(tail.data(), static_cast<std::streamsize>(tail.size()));
        REQUIRE(file.good());
    }
    REQUIRE(std::filesystem::file_size(tmp.path) == size);

    peg::FileSource<char, 4096> fs{tmp.path};
    REQUIRE(fs.size() == size);
    CHECK(fs.at(0) == 'h');
    CHECK(fs.at(63) == 'h');
    CHECK(fs.at(64) == '\0');
    for (const std::uintmax_t pos : {2 * gib - 3, 2 * gib - 1, 2 * gib, 2 * gib + 1}) {
        CAPTURE(pos);
        CHECK(fs.at(static_cast<std::size_t>(pos)) == '\0');
    }
    CHECK(fs.at(static_cast<std::size_t>(size - tail.size() - 1)) == '\0');
    for (std::size_t i = 0; i < tail.size(); ++i) {
        CHECK(fs.at(static_cast<std::size_t>(size - tail.size() + i)) == tail[i]);
    }
    CHECK(fs.at(0) == 'h');
    CHECK(fs.at(static_cast<std::size_t>(size - 1)) == tail.back());

    auto ctx = peg::from_file<char, 4096>(tmp.path);
    CHECK(ctx.input_size() == size);
    ctx.reset(static_cast<std::size_t>(size - tail.size()));
    CHECK_FALSE(ctx.ended());
    for (const char c : tail) {
        CHECK(ctx.current() == c);
        ctx.next();
    }
    CHECK(ctx.ended());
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

// A directory is not a regular file: FileSource refuses it when it is opened
// and reads nothing of it (fopen on Windows, std::filesystem::file_size on
// POSIX, where a directory opens).
TEST_CASE("filesource-refuses-a-directory")
{
    CHECK(v2test::throws<std::runtime_error>(
        [&] { (void)peg::FileSource<char, 64>{std::string{PEGLIB_TEST_DATA_DIR}}; }));
}

#if !defined(_WIN32)
// A pipe is not a regular file: FileSource refuses it when it is opened
// (std::filesystem::file_size) and reads none of it. /dev/fd/N names the
// read end of a pipe on Linux and macOS.
TEST_CASE("filesource-refuses-a-pipe")
{
    int fds[2] = {-1, -1};
    REQUIRE(pipe(fds) == 0);
    REQUIRE(write(fds[1], "a=1;", 4) == 4);
    close(fds[1]);

    const std::string pipe_end = "/dev/fd/" + std::to_string(fds[0]);
    CHECK(v2test::throws<std::runtime_error>([&] { (void)peg::FileSource<char, 64>{pipe_end}; }));

    close(fds[0]);
}
#endif

TEST_CASE("filesource-moves-into-a-context")
{
    peg::FileSource<char, 64> fs{license_path()};
    const std::size_t size = fs.size();
    peg::Context ctx{std::move(fs)};
    CHECK(ctx.input_size() == size);
    CHECK_FALSE(ctx.ended());
    // The moved-from source is closed and does not double-close the file.
}
