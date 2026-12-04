// Corpus acceptance: runs closure.lua end-to-end through the evaluator.
//
// closure.lua exercises closures, upvalues, the for-loop control-variable
// capture semantics, and debug.upvalueid/upvaluejoin identity sharing. It
// requires 'debug' (seeded into package.loaded). Exercises the M4.2 debug
// library + the M4.2c upvalue-cell model + the M4.2d evaluator upvaluejoin
// routing.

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

TEST_CASE("corpus: closure.lua")
{
    std::string path = YUESHI_CORPUS_DIR "/lua-5.4.8-tests/closure.lua";
    std::ifstream is(path, std::ios::binary);
    REQUIRE(is.good());
    std::string source{std::istreambuf_iterator<char>{is}, {}};

    ys::lua::State state;
    bool ok = false;
    try {
        state.run_string(source);
        ok = true;
    } catch (...) { ok = false; }
    CHECK(ok);
}
