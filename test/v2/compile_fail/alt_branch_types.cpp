// expect: peglib: alternation branches must share a result type
// Two characters or one: the branches of an alternation must agree.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, void)
{
    RULE(start) { return (tok('a') >> tok('b')) | tok('c'); };
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
