// expect: number
// ACT names its rule; the rule has to exist by then. (The name lookup fails
// first, before the macro's own static_assert can say so.)
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    ACT(number) = [](peg::Span) -> int {
        return 1;
    };
    RULE(number) { return +digit; };
    PEG_START(number);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
