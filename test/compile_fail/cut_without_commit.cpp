// expect: peglib: cut must be inside commit
#include "peglib.h"
struct PEG_GRAMMAR(CutWithoutCommit)
{
    RULE(r) { return ch('x') >> cut; };
    PEG_START(r);
};

void use()
{
    const char in[]{""};
    peg::Context ctx{in};
    (void)CutWithoutCommit::parse(ctx);
}
