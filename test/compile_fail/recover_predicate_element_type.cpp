// expect: the predicate is not callable as bool(const Element&)
// A predicate recovery spec has to take the Context's element type, and a
// grammar does not know it. Here it is written for a token and the Context's
// is characters: a char cannot be passed to it.
#include "peglib.h"

#include <string>

struct Token
{
    int id;
};

struct PEG_GRAMMAR(G, int)
{
    RULE(items) { return +tok('7') >> ch(';'); };
    ACT(items) = [](peg::Span, std::vector<char> v) -> int {
        return static_cast<int>(v.size());
    };
    PEG_RECOVER(items, peg::recover_predicate([](const Token& t) { return t.id == ';'; }));
    PEG_START(items);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
