// expect: peglib: parse(ctx) requires PEG_START in grammar
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    RULE(start) { return +digit; };
};

struct EmptyActions
{};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    EmptyActions actions;
    (void)G::parse(ctx, actions);
}
