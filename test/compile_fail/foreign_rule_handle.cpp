// expect: peglib: rule handle is not a RULE of this grammar
// A rule handle of another grammar: its body is not a member of G.
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(H)
{
    RULE(other) { return +digit; };
    PEG_START(other);
};

struct PEG_GRAMMAR(G)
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
