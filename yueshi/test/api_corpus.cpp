// Corpus acceptance: runs api.lua end-to-end through the evaluator.
//
// api.lua is almost entirely testC ("T") driven: the file begins with
// `if T == nil then print "\n>>> skipping API tests without testC"; return end`
// (line 4-7), so with no testC library installed it exits immediately after
// printing the skip banner. This runner confirms that skip path works (the
// file loads and returns cleanly). Real coverage requires the testC library,
// which is an M5-track item. Documented as a vacuous pass.

#include <fstream>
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

TEST_CASE("corpus: api.lua")
{
    std::string path = YUESHI_CORPUS_DIR "/lua-5.4.8-tests/api.lua";
    std::string source = slurp(path.c_str());
    REQUIRE_FALSE(source.empty());

    ys::lua::State state;
    bool ok = false;
    try {
        state.run_string(source);
        ok = true;
    } catch (...) { ok = false; }
    CHECK(ok);
}
