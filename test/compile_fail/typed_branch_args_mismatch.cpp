// expect: peglib: Actions cannot reduce this rule
#include "peglib.h"

struct PEG_GRAMMAR(G)
{
    RULE(a, int) { return tok(digit); };
    RULE(start) { return a >> a; };
    PEG_START(start);
};

struct BadActions
{
    auto reducer(G::start_tag)
    {
        return [](peg::Span, double) {
            return 1;
        };
    }
};

void use()
{
    const char in[] = "12";
    peg::Context ctx{in};
    BadActions bad;
    (void)G::parse(ctx, bad);
}
