// expect: a_tag
// The same rule twice: the tag (and the handle, and the body) is redefined.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, void)
{
    RULE(a) { return +digit; };
    RULE(a) { return +alpha; };
    PEG_START(a);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
