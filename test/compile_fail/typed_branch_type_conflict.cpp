// expect: peglib: Actions cannot reduce this rule
#include "peglib.h"

struct PEG_GRAMMAR(G)
{
    RULE(left_branch, std::string) { return lit("x"); };
    RULE(right_branch, int) { return lit("y"); };
    RULE(start) { return left_branch | right_branch; };
    PEG_START(start);
};

struct EmptyActions
{};

void use()
{
    const char in[] = "x";
    peg::Context ctx{in};
    EmptyActions empty;
    (void)G::parse(ctx, empty);
}
