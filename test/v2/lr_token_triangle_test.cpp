// Token-level left-recursion seed-grow, in the shape a tokenizing parser
// (yueshi's Lua grammar) uses: a non-integral element type and a functioncall
// written with a repetition body
//     functioncall = (call_plain | call_method) >> *(args | call_method_tail)
// routed through the indirect / mutual cycle
//     exp -> prefixexp -> var -> var_field -> prefixexp
//
// Ported from the v1 lr_token_triangle_test.cpp. The grammar is a class
// template so the branch order of `var` is a parameter; v1 rebuilt one
// mutable grammar per permutation.
#include "doctest.h"

#include <string>
#include <vector>

#include "support.hpp"

namespace
{

struct Tok
{
    int id = 0;
    std::string text; // only meaningful for names
    bool operator==(const Tok&) const = default;
};

enum : int
{
    T_NAME = 1,
    T_DOT,
    T_LBRACK,
    T_RBRACK,
    T_LPAREN,
    T_RPAREN,
    T_COLON,
    T_DIGIT,
    T_COMMA,
    T_EOF
};

// A captureless token predicate for one id (stored by type in pred()).
template<int Id>
struct is_tok
{
    constexpr bool operator()(const Tok& t) const { return t.id == Id; }
};

auto mk(int id, std::string text = "") -> Tok
{
    return Tok{id, std::move(text)};
}

// The factored triangle. P0..P2 is the order of var's branches:
// 0 = var_name (base), 1 = var_index, 2 = var_field.
template<int P0, int P1, int P2>
struct Triangle : peg::grammar<Triangle<P0, P1, P2>, void>
{
    template<int I>
    static constexpr auto var_part()
    {
        if constexpr (I == 0) {
            return var_name;
        } else if constexpr (I == 1) {
            return var_index;
        } else {
            return var_field;
        }
    }

    // One token leaf per id. (A character operand cannot be used here: the
    // element type is Tok.)
    template<int Id>
    static constexpr auto t()
    {
        return peg::pred(is_tok<Id>{});
    }

    RULE(Name) { return t<T_NAME>(); };
    RULE(args) { return t<T_LPAREN>() >> -explist >> t<T_RPAREN>(); };
    RULE(explist) { return exp >> *(t<T_COMMA>() >> exp); };
    RULE(var_name) { return Name; };
    RULE(var_field) { return prefixexp >> t<T_DOT>() >> Name; };
    RULE(var_index) { return prefixexp >> t<T_LBRACK>() >> exp >> t<T_RBRACK>(); };
    RULE(call_plain) { return prefixexp >> args; };
    RULE(call_method) { return prefixexp >> t<T_COLON>() >> Name >> args; };
    RULE(call_method_tail) { return t<T_COLON>() >> Name >> args; };
    RULE(functioncall) { return (call_plain | call_method) >> *(args | call_method_tail); };
    RULE(prefixexp) { return functioncall | var | (t<T_LPAREN>() >> exp >> t<T_RPAREN>()); };
    RULE(exp) { return prefixexp | t<T_DIGIT>(); };
    RULE(var) { return var_part<P0>() | var_part<P1>() | var_part<P2>(); };
    RULE(chunk) { return exp; };
    PEG_START(chunk);
};

using BaseFirst = Triangle<0, 1, 2>;   // matches only the seed (a grammar-ordering flaw)
using SuffixFirst = Triangle<2, 1, 0>; // grows

// yueshi EOS semantics: the stream ends in a T_EOF sentinel that no rule
// consumes. A full parse consumes everything EXCEPT the sentinel.
template<class G>
bool ok_tok(std::vector<Tok> input)
{
    input.push_back(mk(T_EOF));
    peg::Context ctx{input};
    return G::parse(ctx) && ctx.mark() + 1 == ctx.input_size();
}

struct Input
{
    const char* label;
    std::vector<Tok> toks;
};

const std::vector<Input> inputs = {
    {"a", {mk(T_NAME, "a")}},
    {"a.b", {mk(T_NAME, "a"), mk(T_DOT), mk(T_NAME, "b")}},
    {"a.b.c", {mk(T_NAME, "a"), mk(T_DOT), mk(T_NAME, "b"), mk(T_DOT), mk(T_NAME, "c")}},
    {"a[1]", {mk(T_NAME, "a"), mk(T_LBRACK), mk(T_DIGIT, "1"), mk(T_RBRACK)}},
    {"a()", {mk(T_NAME, "a"), mk(T_LPAREN), mk(T_RPAREN)}},
    {"a()()", {mk(T_NAME, "a"), mk(T_LPAREN), mk(T_RPAREN), mk(T_LPAREN), mk(T_RPAREN)}},
};

template<class G>
std::string row()
{
    std::string out;
    for (const Input& in : inputs) {
        out += ok_tok<G>(in.toks) ? "Y " : "N ";
    }
    return out;
}

} // namespace

TEST_CASE("lr-token-triangle: the branch order of var decides whether it grows")
{
    // Data (as in the v1 run): base-first grows the field and index forms
    // only; suffix-first grows every form.
    const std::string base = row<BaseFirst>();
    const std::string suffix = row<SuffixFirst>();
    MESSAGE("base-first   : " << base);
    MESSAGE("suffix-first : " << suffix);
    CHECK(base == "Y N N N Y Y "); // the same data as the v1 run
    CHECK(suffix == "Y Y Y Y Y Y ");
}

// ---------------------------------------------------------------------------
// HARD assertions: the suffix-first ordering grows every suffix form at the
// token level, including the repetition-bodied functioncall.
// ---------------------------------------------------------------------------
TEST_CASE("lr-token-triangle: suffix-first grows all suffix forms")
{
    CHECK_MESSAGE(ok_tok<SuffixFirst>(inputs[0].toks), "a - seed must at least plant");
    CHECK_MESSAGE(ok_tok<SuffixFirst>(inputs[1].toks), "a.b - one field suffix");
    CHECK_MESSAGE(ok_tok<SuffixFirst>(inputs[2].toks), "a.b.c - two field suffixes");
    CHECK_MESSAGE(ok_tok<SuffixFirst>(inputs[3].toks), "a[1] - index suffix");
    CHECK_MESSAGE(ok_tok<SuffixFirst>(inputs[4].toks), "a() - call suffix");
    CHECK_MESSAGE(ok_tok<SuffixFirst>(inputs[5].toks), "a()() - chained-call suffix");
}

PEG_GRAMMAR(TokIsG, void)
{
    RULE(dot_name)
    {
        return tok_is<Tok, int>{T_DOT} >> tok_is<Tok, int>{T_NAME};
    };
    PEG_START(dot_name);
};

TEST_CASE("lr-token-triangle: tok_is matches a token by id")
{
    const std::vector<Tok> good{mk(T_DOT), mk(T_NAME, "x")};
    peg::Context ctx{good};
    CHECK(TokIsG::parse(ctx));
    CHECK(ctx.mark() == 2);

    const std::vector<Tok> bad{mk(T_DOT), mk(T_DIGIT, "1")};
    peg::Context ctx2{bad};
    CHECK_FALSE(TokIsG::parse(ctx2));
    CHECK(ctx2.mark() == 0);
    // A failed token leaf reports "<token>".
    REQUIRE(ctx2.expected().size() == 1);
    CHECK(ctx2.expected().begin()->text == "<token>");
}
