// expect: entry
// PEG_START before its rule: the handle does not exist yet.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, void)
{
    PEG_START(entry);
    RULE(entry) { return +digit; };
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
