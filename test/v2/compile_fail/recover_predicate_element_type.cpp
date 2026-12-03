// expect: the predicate's element type
// A predicate recovery spec is written for one element type, and the
// Context's is another.
#include "peglib/v2/peglib.h"

#include <string>

struct PEG_GRAMMAR(G, int)
{
    RULE(items) { return +tok('7') >> ch(';'); };
    ACT(items) = [](peg::Span, std::vector<char> v) -> int {
        return static_cast<int>(v.size());
    };
    PEG_RECOVER(items, peg::recover_predicate([](int c) { return c == ';'; }));
    PEG_START(items);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse(ctx);
}
