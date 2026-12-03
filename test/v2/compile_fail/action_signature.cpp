// expect: peglib: ACT(name): the action must be callable
// The body yields one char per match; the action asks for two.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    RULE(number) { return tok('7'); };
    ACT(number) = [](peg::Span, char a, char b) -> int {
        return a + b;
    };
    PEG_START(number);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
