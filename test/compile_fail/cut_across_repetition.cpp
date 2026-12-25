// expect: peglib: cut must be inside commit
#include "peglib.h"
struct PEG_GRAMMAR(CutAcrossRepetition)
{
    RULE(r) { return commit(*(ch('x') >> cut >> ch('y'))); };
    PEG_START(r);
};

void use()
{
    const char in[]{""};
    peg::Context ctx{in};
    (void)CutAcrossRepetition::parse(ctx);
}
