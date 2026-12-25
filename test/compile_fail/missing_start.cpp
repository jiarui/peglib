// expect: peglib: parse(ctx) requires PEG_START in grammar
// parse(ctx) needs a PEG_START, and this grammar has none.
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    RULE(start) { return +digit; };
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
