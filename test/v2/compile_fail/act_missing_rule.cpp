// expect: nothere
// ACT for a rule that is not in the grammar at all.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    ACT(nothere) = [](peg::Span) -> int {
        return 1;
    };
    RULE(number) { return tok('7'); };
    ACT(number) = [](peg::Span, char c) -> int {
        return c;
    };
    PEG_START(number);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse_ast(ctx);
}
