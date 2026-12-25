// expect: peglib: recognize(ctx) requires PEG_START in grammar
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    RULE(start) { return +digit; };
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::recognize(ctx);
}
