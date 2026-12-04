// Corpus acceptance: runs bitwise.lua end-to-end through the evaluator.
//
// bitwise.lua requires "bwcoercion" (a sibling module that installs string
// metatable metamethods for bitwise ops), so the runner prepends the corpus
// directory to package.path before running. Exercises the full bitwise library
// and the string-metatable-driven bwcoercion behavior (M3.8 coercion work).

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#include "doctest.h"
#include "lua/state.h"

namespace
{
    std::string slurp(const char* path)
    {
        std::ifstream is(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{is}, {}};
    }
}

TEST_CASE("corpus: bitwise.lua")
{
    std::string path = YUESHI_CORPUS_DIR "/lua-5.4.8-tests/bitwise.lua";
    std::ifstream is(path, std::ios::binary);
    REQUIRE(is.good());
    std::string source{std::istreambuf_iterator<char>{is}, {}};

    // Prepend a package.path entry for the corpus dir so require"bwcoercion"
    // resolves to the sibling bwcoercion.lua in the same directory.
    std::string pre =
        "package.path = package.path .. ';"
        YUESHI_CORPUS_DIR
        "/lua-5.4.8-tests/?.lua'\n";
    source = pre + source;

    ys::lua::State state;
    bool ok = false;
    try {
        state.run_string(source);
        ok = true;
    } catch (...) { ok = false; }
    CHECK(ok);
}
