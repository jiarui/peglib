// expect: peglib: ACT(name): the action must be callable
// The bad rule is not the start rule: it is still checked, where it is used.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    RULE(start) { return inner >> eof; };
    RULE(inner) { return tok('x') >> tok('y'); };
    ACT(inner) = [](peg::Span) -> int {
        return 1;
    }; // the body gives two chars
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
