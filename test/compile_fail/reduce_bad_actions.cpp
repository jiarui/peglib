// expect: peglib: Actions cannot reduce this rule
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    RULE(start, int) { return +tok(digit); };
    PEG_START(start);
};

struct BadActions
{};

void use()
{
    const std::string in{"12"};
    peg::Context ctx{in};
    auto parsed = G::parse(ctx);
    BadActions bad;
    (void)parsed.reduce(bad);
}
