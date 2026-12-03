// expect: entry
// PEG_LABEL before its rule, the same way.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, void)
{
    PEG_LABEL(entry, "an entry");
    RULE(entry) { return +digit; };
    PEG_START(entry);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
