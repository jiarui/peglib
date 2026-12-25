// expect: start_handle_missing
// PEG_START before its rule: the handle does not exist yet.
#include "peglib.h"

#include <string>

struct PEG_GRAMMAR(G)
{
    PEG_START(start_handle_missing);
    RULE(start_handle_missing) { return +digit; };
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
