// expect: _peg_start
// parse(ctx) needs a PEG_START, and this grammar has none.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, void)
{
    RULE(start) { return +digit; };
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
