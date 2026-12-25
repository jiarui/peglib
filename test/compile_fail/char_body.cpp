// expect: peglib: RULE body must be a peg expression
// A lone character is not an expression (only next to a peg operand).
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    RULE(start) { return 'a'; };
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
