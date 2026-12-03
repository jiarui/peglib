// expect: peglib: rule without ACT
// Without an ACT a rule is its body's value; here that is a char, not an int.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    RULE(number) { return tok('7'); };
    PEG_START(number);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
