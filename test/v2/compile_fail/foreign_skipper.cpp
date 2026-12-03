// expect: ws_body
// PEG_SKIPPER naming another grammar's rule: the same mistake, one line down.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(H, void)
{
    RULE(ws) { return +space; };
    PEG_START(ws);
};

struct PEG_GRAMMAR(G, void)
{
    RULE(start) { return +digit; };
    PEG_SKIPPER(H::ws);
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
