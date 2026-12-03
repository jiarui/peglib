// expect: captur
// An action is a lambda at class scope: there is nothing for it to capture.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    static constexpr int bias = 1;
    RULE(number) { return tok('7'); };
    ACT(number) = [bias](peg::Span, char c) -> int {
        return bias + c;
    };
    PEG_START(number);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
