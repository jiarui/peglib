// expect: has no .id to compare with the set
// sync_set compares a token with the set by its .id, as tok_is matches a
// token by it. A token with no .id gives it nothing to compare: the rule does
// not compile (recover_predicate is for anything else).
#include "peglib.h"

#include <vector>

struct Token
{
    int kind;
    friend bool operator==(const Token&, const Token&) = default;
};

struct PEG_GRAMMAR(G, void)
{
    RULE(items) { return *peg::ch<Token>{Token{1}}; };
    PEG_RECOVER(items, peg::sync_set({1}));
    PEG_START(items);
};

void use()
{
    const std::vector<Token> tokens{Token{1}};
    peg::Context ctx{tokens};
    (void)G::parse(ctx);
}
