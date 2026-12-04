// goto corpus acceptance: runs the FULL official lua-5.4.8-tests/goto.lua
// end-to-end through the evaluator (lex + parse + goto_check + eval).
//
// The full file exercises: compile-time goto checks (R1-R4), runtime goto
// behavior, debug.upvalueid sharing topology (M4.2c), and <close> +
// backward-goto scope closing (M4.1d). All dependencies shipped; the M3.5
// stripped fixture (test/corpus/m3.5/goto_runtime.lua) is no longer used.

#include <cstdlib>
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

#ifndef YUESHI_CORPUS_DIR
#define YUESHI_CORPUS_DIR "."
#endif
}

TEST_CASE("goto corpus: full official goto.lua")
{
    std::string path =
        YUESHI_CORPUS_DIR "/lua-5.4.8-tests/goto.lua";
    std::string source = slurp(path.c_str());
    REQUIRE(!source.empty());

    ys::lua::State state;

    bool ok = state.run_file(path);
    CHECK(ok);
    // If run_file returns true, the chunk completed without error.
    // The print'OK' at the end of goto.lua confirms all
    // assertions passed (any failure would throw via assert()).
}
