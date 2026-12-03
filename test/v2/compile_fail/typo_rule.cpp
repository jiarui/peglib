// expect: missing_rule
// A rule that references one nobody wrote: a name lookup error, in the body.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, void)
{
    RULE(start) { return +digit >> missing_rule; };
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
