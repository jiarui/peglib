// Left-recursion seed-grow across a factored suffix sub-rule, on the v2
// engine. Ported from the v1 lr_triangle_repro_test.cpp.
//
// Regression coverage for the grow-loop fixed-point fix: an indirect / mutual
// left-recursion cycle whose inner head grows a suffix in one iteration, then
// re-parses to a shorter (regressed) result in the next, must NOT let the
// regressed result overwrite the grown one.
//
// ORDERING NOTE (PEG ordered choice + seed-grow): for a left-recursive head
// to GROW, the recursive (suffix) branches must be tried BEFORE the base
// case, and a call-style branch must precede a bare-name branch in a shared
// prefixexp. Otherwise the base branch matches the seed and short-circuits
// the alternation before the recursive branch can extend it. This mirrors
// how a real Lua grammar must be written (see yueshi's parser_conv.h).
#include "doctest.h"

#include <string>

#include "support.hpp"

namespace
{

// ASCII letters only (no std::isalpha: undefined for negative char).
constexpr auto is_name = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
};

// Succeed only on full consumption (a partial match would mask a "grew only
// the seed" failure).
template<class G, class Tag>
bool ok(peg::rule_ref<Tag> rule, std::string input)
{
    peg::Context ctx{input};
    return G::parse(rule, ctx) && ctx.ended();
}

} // namespace

// ---------------------------------------------------------------------------
// Baseline: the left-recursive suffix `prefixexp '.' Name` written INLINE
// inside var's alternation. Suffix branches first, call before var.
// ---------------------------------------------------------------------------
PEG_GRAMMAR(T1, void)
{
    RULE(Name)
    {
        return pred(is_name);
    };
    RULE(args)
    {
        return lit("()");
    };
    RULE(var)
    {
        return (prefixexp >> '.' >> Name) | (prefixexp >> '[' >> exp >> ']') | Name;
    };
    RULE(functioncall)
    {
        return (prefixexp >> args) | (prefixexp >> ':' >> Name >> args);
    };
    RULE(prefixexp)
    {
        return functioncall | var | ('(' >> exp >> ')');
    };
    RULE(exp)
    {
        return prefixexp | rng('0', '9');
    };
    RULE(chunk)
    {
        return exp;
    };
    PEG_START(chunk);
};

TEST_CASE("LR-triangle: inline suffix in var alternation (baseline)")
{
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a"), "base case");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a.b"), "one suffix");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a.b.c"), "two suffixes");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a()"), "plain call");
    CHECK_MESSAGE(ok<T1>(T1::chunk, "a()()"), "chained call");
}

// ---------------------------------------------------------------------------
// The shape the grow-loop fix targets: identical grammar, but each suffix
// production factored into its own named rule. This is the indirect / mutual
// left-recursion cycle
//     exp -> prefixexp -> var -> var_field -> prefixexp
// ---------------------------------------------------------------------------
PEG_GRAMMAR(T2, void)
{
    RULE(Name)
    {
        return pred(is_name);
    };
    RULE(args)
    {
        return lit("()");
    };
    RULE(var_name)
    {
        return Name;
    };
    RULE(var_field)
    {
        return prefixexp >> '.' >> Name;
    };
    RULE(var_index)
    {
        return prefixexp >> '[' >> exp >> ']';
    };
    RULE(call_plain)
    {
        return prefixexp >> args;
    };
    RULE(call_method)
    {
        return prefixexp >> ':' >> Name >> args;
    };
    RULE(var)
    {
        return var_field | var_index | var_name;
    };
    RULE(functioncall)
    {
        return call_method | call_plain;
    };
    RULE(prefixexp)
    {
        return functioncall | var | ('(' >> exp >> ')');
    };
    RULE(exp)
    {
        return prefixexp | rng('0', '9');
    };
    RULE(chunk)
    {
        return exp;
    };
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

// ---------------------------------------------------------------------------
// Minimal 2-rule reduction (drops functioncall): var = var_field | var_name;
// prefixexp = var.
// ---------------------------------------------------------------------------
PEG_GRAMMAR(T3, void)
{
    RULE(Name)
    {
        return pred(is_name);
    };
    RULE(var_name)
    {
        return Name;
    };
    RULE(var_field)
    {
        return prefixexp >> '.' >> Name;
    };
    RULE(var)
    {
        return var_field | var_name;
    };
    RULE(prefixexp)
    {
        return var;
    };
    RULE(exp)
    {
        return prefixexp;
    };
    RULE(chunk)
    {
        return exp;
    };
    PEG_START(chunk);
};

TEST_CASE("LR-triangle: minimal factored 2-rule reduction grows")
{
    CHECK_MESSAGE(ok<T3>(T3::chunk, "a"), "base case");
    CHECK_MESSAGE(ok<T3>(T3::chunk, "a.b"), "one suffix");
    CHECK_MESSAGE(ok<T3>(T3::chunk, "a.b.c"), "two suffixes");
}

// ---------------------------------------------------------------------------
// The same cycle, entered at a rule other than the head's own top, and
// reused across Contexts: rule entities are shared, memo state is not.
// ---------------------------------------------------------------------------
TEST_CASE("LR-triangle: entities are shared, memo is per Context")
{
    const std::string in{"a.b.c"};
    peg::Context a{in};
    peg::Context b{in};
    CHECK(T2::parse(T2::chunk, a));
    CHECK(a.ended());
    CHECK(T2::parse(T2::exp, b));
    CHECK(b.ended());
    // A failed attempt leaves nothing behind that a later parse would see.
    peg::Context c{in};
    CHECK_FALSE(T2::parse(T2::functioncall, c));
    c.reset(0);
    CHECK(T2::parse(T2::chunk, c));
    CHECK(c.ended());
}
