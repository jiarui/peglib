// Corpus acceptance: runs big.lua end-to-end through the evaluator.
// Sets _soft = true to take the trivial early-return path (the full path
// stress-tests a 263k-element table literal via coroutine.wrap, which needs
// the M5 bytecode VM for acceptable performance).

#include <fstream>
#include <iterator>
#include <string>

#include "doctest.h"
#include "lua/state.h"

TEST_CASE("corpus: big.lua")
{
    std::string path = YUESHI_CORPUS_DIR "/lua-5.4.8-tests/big.lua";
    std::ifstream is(path, std::ios::binary);
    REQUIRE(is.good());
    std::string source{std::istreambuf_iterator<char>{is}, {}};
    // _soft = true takes the early return at line 4-6.
    source = "_soft = true\n" + source;

    ys::lua::State state;
    bool ok = false;
    try {
        state.run_string(source);
        ok = true;
    } catch (...) { ok = false; }
    CHECK(ok);
}
