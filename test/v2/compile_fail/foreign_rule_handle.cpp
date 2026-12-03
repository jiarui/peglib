// expect: other_body
// A rule handle of another grammar: its body is not a member of G.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(H, void)
{
    RULE(other) { return +digit; };
    PEG_START(other);
};

struct PEG_GRAMMAR(G, void)
{
    RULE(start) { return +alpha; };
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(H::other, ctx);
}
