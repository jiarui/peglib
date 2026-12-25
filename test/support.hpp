// Shared helpers for tests: an RAII temp file and exception-check helper.
#pragma once
#include <peglib.h>
#include <peglib/file.h>

#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace peglib_test
{

// RAII temp file: created under PEGLIB_TEST_DATA_DIR and removed on
// destruction, so a REQUIRE that aborts the case (doctest unwinds the stack)
// does not leave a file behind.
struct TmpFile
{
    std::string path;

    explicit TmpFile(std::string_view name)
        : path{std::string(PEGLIB_TEST_DATA_DIR) + "/" + std::string{name}}
    {}
    TmpFile(std::string_view name, std::string_view content) : TmpFile{name} { write(content); }
    ~TmpFile()
    {
        if (!path.empty()) {
            std::remove(path.c_str());
        }
    }
    TmpFile(const TmpFile&) = delete;
    TmpFile& operator=(const TmpFile&) = delete;

    void write(std::string_view content) const
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("TmpFile: cannot open " + path);
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
};

// Does f() throw E? (doctest's CHECK_THROWS_AS evaluates its expression as a
// statement, which discards a [[nodiscard]] result - an error under /WX.)
template<class E, class F>
bool throws(F&& f)
{
    try {
        std::forward<F>(f)();
    } catch (const E&) {
        return true;
    }
    return false;
}

} // namespace peglib_test
