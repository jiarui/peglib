// Left-recursion seed-grow across a factored suffix sub-rule on RecognitionTable.
//
// Regression coverage for the grow-loop fixed-point rule: an indirect / mutual
// left-recursion cycle whose inner head grows a suffix in one iteration, then
// re-parses to a shorter (regressed) result in the next, must NOT let the
// regressed result overwrite the grown one.
//
// ORDERING NOTE (PEG ordered choice + seed-grow): for a left-recursive head
// to GROW, the recursive (suffix) branches must be tried BEFORE the base
// case, and a call-style branch must precede a bare-name branch in a shared
// prefixexp. Otherwise the base branch matches the seed and short-circuits
// the alternation before the recursive branch can extend it.
#include "doctest.h"

#include <string>

#include "support.hpp"

namespace
{

constexpr auto is_name = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
};

// Succeed only on full consumption (a partial match would mask a "grew only
// the seed" failure).
template<class G, class Tag>
bool ok(peg::rule_ref<Tag> rule, std::string input)
{
    peg::Context ctx{input};
    return G::recognize(rule, ctx) && ctx.ended();
}

template<class G, class Tag>
bool ok_parse(peg::rule_ref<Tag> rule, std::string input)
{
    peg::Context ctx{input};
    return static_cast<bool>(G::parse(rule, ctx)) && ctx.ended();
}

} // namespace

struct PEG_GRAMMAR(T1)
{
    RULE(Name) { return pred(is_name); };
    RULE(args) { return lit("()"); };
    RULE(var) { return (prefixexp >> '.' >> Name) | (prefixexp >> '[' >> exp >> ']') | Name; };
    RULE(functioncall) { return (prefixexp >> args) | (prefixexp >> ':' >> Name >> args); };
    RULE(prefixexp) { return functioncall | var | (ch('(') >> exp >> ch(')')); };
    RULE(exp) { return prefixexp | rng('0', '9'); };
    RULE(chunk) { return exp; };
    PEG_START(chunk);
};

TEST_CASE("LR-triangle: inline suffix in var alternation (baseline)")
{
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a"), "base case");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a.b"), "one suffix");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a.b.c"), "two suffixes");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a()"), "plain call");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a()()"), "chained call");
    CHECK_MESSAGE(ok_parse<T1>(T1::chunk, "a.b.c"), "sealed parse full consumption");
}

struct PEG_GRAMMAR(T2)
{
    RULE(Name) { return pred(is_name); };
    RULE(args) { return lit("()"); };
    RULE(var_name) { return Name; };
    RULE(var_field) { return prefixexp >> '.' >> Name; };
    RULE(var_index) { return prefixexp >> '[' >> exp >> ']'; };
    RULE(call_plain) { return prefixexp >> args; };
    RULE(call_method) { return prefixexp >> ':' >> Name >> args; };
    RULE(var) { return var_field | var_index | var_name; };
    RULE(functioncall) { return call_method | call_plain; };
    RULE(prefixexp) { return functioncall | var | (ch('(') >> exp >> ch(')')); };
    RULE(exp) { return prefixexp | rng('0', '9'); };
    RULE(chunk) { return exp; };
    PEG_START(chunk);
};

TEST_CASE("LR-triangle: factored suffix sub-rules")
{
    CHECK_MESSAGE(ok<T2>(T2::chunk, "a"), "base case still works (seed = Name)");
    CHECK_MESSAGE(ok<T2>(T2::chunk, "a.b"), "one suffix");
    CHECK_MESSAGE(ok<T2>(T2::chunk, "a.b.c"), "two suffixes");
    CHECK_MESSAGE(ok<T2>(T2::chunk, "a[1]"), "index suffix");
    CHECK_MESSAGE(ok<T2>(T2::chunk, "a()"), "plain-call suffix");
    CHECK_MESSAGE(ok<T2>(T2::chunk, "a()()"), "chained-call suffix");
}

struct PEG_GRAMMAR(T3)
{
    RULE(Name) { return pred(is_name); };
    RULE(var_name) { return Name; };
    RULE(var_field) { return prefixexp >> ch('.') >> Name; };
    RULE(var) { return var_field | var_name; };
    RULE(prefixexp) { return var; };
    RULE(exp) { return prefixexp; };
    RULE(chunk) { return exp; };
    PEG_START(chunk);
};

struct T3Actions
{
    struct NameR
    {
        using result_type = std::string;
        std::string operator()(peg::Span sp) const { return "n" + std::to_string(sp.start); }
    };
    struct FieldR
    {
        using result_type = std::string;
        std::string operator()(peg::Span, std::string a, std::string b) const
        {
            return "(" + a + "." + b + ")";
        }
    };
    NameR reducer(T3::Name_tag) { return {}; }
    FieldR reducer(T3::var_field_tag) { return {}; }
};

TEST_CASE("LR-triangle: minimal factored 2-rule reduction grows and reduces")
{
    CHECK_MESSAGE(ok<T3>(T3::chunk, "a"), "base case");
    CHECK_MESSAGE(ok<T3>(T3::chunk, "a.b"), "one suffix");
    CHECK_MESSAGE(ok<T3>(T3::chunk, "a.b.c"), "two suffixes");

    std::string in = "a.b.c";
    peg::Context ctx{in};
    T3Actions actions;
    auto v = T3::parse(ctx, actions);
    REQUIRE(v.has_value());
    // Three Name leaves built at positions 0, 2, 4 via var_name transparent pass-through.
    CHECK(*v == "((n0.n2).n4)");
    CHECK(ctx.ended());
}

TEST_CASE("LR-triangle: entries are per grammar, memo is per Context")
{
    const std::string in{"a.b.c"};
    peg::Context a{in};
    peg::Context b{in};
    CHECK(T2::recognize(T2::chunk, a));
    CHECK(a.ended());
    CHECK(T2::recognize(T2::exp, b));
    CHECK(b.ended());
    // A failed attempt leaves nothing behind that a later parse would see.
    peg::Context c{in};
    CHECK_FALSE(T2::recognize(T2::functioncall, c));
    c.reset(0);
    CHECK(T2::recognize(T2::chunk, c));
    CHECK(c.ended());
}
