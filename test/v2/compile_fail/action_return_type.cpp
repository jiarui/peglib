// expect: peglib: ACT(name): the action must be callable
// The action returns something the rule's type cannot hold.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    RULE(number) { return tok('7'); };
    ACT(number) = [](peg::Span, char) -> const char* {
        return "never";
    };
    PEG_START(number);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
