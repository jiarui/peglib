// expect: the Context's element type is not a character
// recover_eol syncs at the next line break. A token stream has none: the rule
// does not compile (recover_predicate is for a token stream).
#include "peglib.h"

#include <vector>

struct Token
{
    int id;
};

struct PEG_GRAMMAR(G, void)
{
    RULE(items) { return *peg::tok_is<Token, int>{1}; };
    PEG_RECOVER(items, peg::recover_eol());
    PEG_START(items);
};

void use()
{
    const std::vector<Token> tokens{Token{1}};
    peg::Context ctx{tokens};
    (void)G::parse(ctx);
}
