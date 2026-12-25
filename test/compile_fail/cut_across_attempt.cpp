// expect: peglib: cut must be inside commit
#include "peglib.h"
struct PEG_GRAMMAR(CutAcrossAttempt)
{
    RULE(r) { return commit(attempt(ch('x') >> cut >> ch('y'))); };
    PEG_START(r);
};

void use()
{
    const char in[]{""};
    peg::Context ctx{in};
    (void)CutAcrossAttempt::parse(ctx);
}
