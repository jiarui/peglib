// expect: a value leaf with a static fold()
// A value leaf of one's own says how it parses; parse_ast needs the value
// too, and nothing says what the node yields.
#include "peglib/v2/peglib.h"

#include <string>

struct Num
{
    using is_peg = void;
    template<class Ctx>
    using result_type = int;
    template<class Ctx>
    static constexpr bool produces_node = true;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        auto* node = ctx.make_node();
        node->start = ctx.mark();
        node->end = node->start + 1;
        return {true, node};
    }
};

struct PEG_GRAMMAR(G, int)
{
    RULE(start) { return Num{} >> eof; };
    PEG_START(start);
};

void use()
{
    const std::string in{"1"};
    peg::Context ctx{in};
    (void)G::parse_ast(ctx);
}
