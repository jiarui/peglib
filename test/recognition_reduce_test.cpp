// R2 typed SemanticActions reduction, seal publication and ParseResult tests.
#include "doctest.h"

#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <peglib.h>
#include <peglib/parse.h>

namespace
{

using DiagCtx = peg::Context<char, void, peg::diag_none>;
using peg::BodyItem;
using peg::BodyItemKind;
using peg::EntryFlags;
using peg::EntryRef;
using peg::EntryView;
using peg::grammar_rule_id;
using peg::has_flag;
using peg::MatchStatus;
using peg::RecognitionTable;
using peg::Span;

// ---------------------------------------------------------------------------
// Grammar and typed Actions without ACT or grammar-wide NodeType.
// ---------------------------------------------------------------------------

struct CalcR2 : peg::grammar<CalcR2>
{
    RULE(number) { return +tok(digit); };
    RULE(factor) { return number | (ch('(') >> expr >> ch(')')); };
    RULE(term) { return factor >> *(ch('*') >> factor); };
    RULE(expr) { return term >> *((tok(ch('+')) | tok(ch('-'))) >> term); };
    RULE(list) { return number >> *(ch(',') >> number); };
    RULE(sep_pair) { return number >> *(ch(',') >> number); };
    PEG_START(expr);
};

struct CalcTyped
{
    struct NumberReducer
    {
        long long operator()(peg::Span, const std::vector<char>& digits)
        {
            long long n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };

    struct TermReducer
    {
        long long operator()(peg::Span, long long first, const std::vector<long long>& rest)
        {
            long long acc = first;
            for (long long v : rest) {
                acc *= v;
            }
            return acc;
        }
    };

    struct ExprReducer
    {
        long long
        operator()(peg::Span, long long first, const std::vector<std::tuple<char, long long>>& rest)
        {
            long long acc = first;
            for (const auto& item : rest) {
                const char op = std::get<0>(item);
                const long long rhs = std::get<1>(item);
                acc = op == '+' ? acc + rhs : acc - rhs;
            }
            return acc;
        }
    };

    struct ListReducer
    {
        long long operator()(peg::Span, std::vector<long long> values)
        {
            long long sum = 0;
            for (long long v : values) {
                sum += v;
            }
            return sum;
        }
    };

    NumberReducer reducer(CalcR2::number_tag) { return {}; }
    TermReducer reducer(CalcR2::term_tag) { return {}; }
    ExprReducer reducer(CalcR2::expr_tag) { return {}; }
    ListReducer reducer(CalcR2::list_tag) { return {}; }
};

struct IrTyped
{
    struct NumberReducer
    {
        std::string operator()(peg::Span, const std::vector<char>& digits)
        {
            return "N(" + std::string(digits.begin(), digits.end()) + ")";
        }
    };
    struct FactorReducer
    {
        std::string operator()(peg::Span, std::string v) { return v; }
    };
    struct TermReducer
    {
        std::string operator()(peg::Span, std::string first, const std::vector<std::string>& rest)
        {
            std::string out = first;
            for (const auto& s : rest) {
                out += "*" + s;
            }
            return out;
        }
    };
    struct ExprReducer
    {
        std::string operator()(peg::Span,
                               std::string first,
                               const std::vector<std::tuple<char, std::string>>& rest)
        {
            std::string out = first;
            for (const auto& item : rest) {
                out += std::string(1, std::get<0>(item)) + std::get<1>(item);
            }
            return out;
        }
    };

    NumberReducer reducer(CalcR2::number_tag) { return {}; }
    FactorReducer reducer(CalcR2::factor_tag) { return {}; }
    TermReducer reducer(CalcR2::term_tag) { return {}; }
    ExprReducer reducer(CalcR2::expr_tag) { return {}; }
};

static_assert(!peg::FixedValueActions<CalcTyped>);
static_assert(peg::TypedRuleFor<CalcR2, CalcR2::expr_tag, CalcTyped, DiagCtx>);
static_assert(peg::TypedRuleFor<CalcR2, CalcR2::factor_tag, CalcTyped, DiagCtx>);
static_assert(
    std::is_same_v<peg::rule_semantic_value_t<CalcR2, CalcR2::factor_tag, CalcTyped, DiagCtx>,
                   long long>);

// Both signatures present: normal positional signature must win.
struct BothSepActions
{
    struct NumberReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            return CalcTyped{}.reducer(CalcR2::number_tag{})(peg::Span{}, d);
        }
    };
    struct SepPairReducer
    {
        long long operator()(peg::Span, long long first, const std::vector<long long>& rest)
        {
            (void)rest;
            return first * 1000;
        }
        long long operator()(peg::Span, std::vector<long long> all)
        {
            return static_cast<long long>(all.size());
        }
    };

    NumberReducer reducer(CalcR2::number_tag) { return {}; }
    SepPairReducer reducer(CalcR2::sep_pair_tag) { return {}; }
};

// Only the 1-vector overload: separated-list fallback seeds and verifies.
struct SepOnlyActions
{
    struct NumberReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            return CalcTyped{}.reducer(CalcR2::number_tag{})(peg::Span{}, d);
        }
    };
    struct SepPairReducer
    {
        long long operator()(peg::Span, const std::vector<long long>& all)
        {
            long long sum = 0;
            for (long long v : all) {
                sum += v;
            }
            return sum + 77;
        }
    };

    NumberReducer reducer(CalcR2::number_tag) { return {}; }
    SepPairReducer reducer(CalcR2::sep_pair_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<CalcR2, CalcR2::sep_pair_tag, SepOnlyActions, DiagCtx>);
static_assert(!peg::TypedRuleFor<CalcR2, CalcR2::sep_pair_tag, CalcTyped, DiagCtx>);

// Cross-check grammar with RULE(name, T) anchors on every rule: paired with CalcR2
// (Map-inferred results) to compare anchored and Map-inferred paths on the same
// engine, alongside curated pinned expectations.
struct RefCalcR2 : ::peg::grammar<RefCalcR2>
{
    RULE(number, long long) { return +tok(digit); };
    RULE(factor, long long) { return number | (ch('(') >> expr >> ch(')')); };
    RULE(term, long long) { return factor >> *(ch('*') >> factor); };
    RULE(expr, long long) { return term >> *((tok(ch('+')) | tok(ch('-'))) >> term); };
};

struct RefCalcActions
{
    struct NumR
    {
        using result_type = long long;
        long long operator()(peg::Span, const std::vector<char>& digits) const
        {
            long long n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct FactorR
    {
        long long operator()(peg::Span, long long v) const { return v; }
    };
    struct TermR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long first, std::vector<long long> rest) const
        {
            long long acc = first;
            for (long long v : rest) {
                acc *= v;
            }
            return acc;
        }
    };
    struct ExprR
    {
        using result_type = long long;
        long long
        operator()(peg::Span, long long first, std::vector<std::tuple<char, long long>> rest) const
        {
            long long acc = first;
            for (const auto& item : rest) {
                acc = std::get<0>(item) == '+' ? acc + std::get<1>(item) : acc - std::get<1>(item);
            }
            return acc;
        }
    };
    NumR reducer(RefCalcR2::number_tag) { return {}; }
    FactorR reducer(RefCalcR2::factor_tag) { return {}; }
    TermR reducer(RefCalcR2::term_tag) { return {}; }
    ExprR reducer(RefCalcR2::expr_tag) { return {}; }
};

// ---------------------------------------------------------------------------
// Typed value cross-check: curated pinned values + anchored-vs-Map path
// consistency over random inputs + shortcut vs sealed ParseResult consistency.
// ---------------------------------------------------------------------------

TEST_CASE("typed reduction: curated values and anchored vs Map-inferred cross-check")
{
    CalcTyped actions;
    RefCalcActions ref_actions;
    {
        struct CuratedCase
        {
            const char* text;
            long long value;
        };
        const CuratedCase curated[] = {
            {"1+2*3", 7}, {"(1+2)*3", 9}, {"10-3-2", 5}, {"2*3+4*5", 26}, {"7*8-6*2", 44}};
        for (const auto& cc : curated) {
            std::string in = cc.text;
            DiagCtx ctx{in};
            auto v = CalcR2::parse(CalcR2::expr, ctx, actions);
            CAPTURE(in);
            REQUIRE(v.has_value());
            CHECK(*v == cc.value);
            CHECK(ctx.ended());
        }
        {
            std::string in = "1+2*3-4";
            DiagCtx ctx{in};
            auto v = CalcR2::parse(CalcR2::expr, ctx, actions);
            REQUIRE(v.has_value());
            CHECK(*v == 3);
        }
    }

    std::mt19937 rng{20261224u};
    static constexpr char alphabet[] = "12+3*-,()";
    std::size_t cases = 0;

    for (int round = 0; round < 1200; ++round) {
        std::string input;
        const std::size_t len = rng() % 22u;
        for (std::size_t i = 0; i < len; ++i) {
            input.push_back(alphabet[rng() % (sizeof(alphabet) - 1u)]);
        }
        const std::size_t start = len == 0 ? 0 : rng() % (len + 1u);

        for (int which = 0; which < 3; ++which) {
            DiagCtx lctx{input};
            DiagCtx rctx{input};
            lctx.reset(start);
            rctx.reset(start);

            std::optional<long long> reference;
            std::optional<long long> shortcut;
            bool parsed_flag = false;
            long long from_table = -1;
            std::size_t lpos = start;
            std::size_t rpos = start;

            if (which == 0) {
                reference = RefCalcR2::parse(RefCalcR2::expr, lctx, ref_actions);
                lpos = lctx.mark();
                shortcut = CalcR2::parse(CalcR2::expr, rctx, actions);
                rpos = rctx.mark();
                rctx.reset(start);
                auto parsed = CalcR2::parse(CalcR2::expr, rctx);
                parsed_flag = static_cast<bool>(parsed);
                if (parsed) {
                    from_table = parsed.reduce(actions);
                }
            } else if (which == 1) {
                reference = RefCalcR2::parse(RefCalcR2::term, lctx, ref_actions);
                lpos = lctx.mark();
                shortcut = CalcR2::parse(CalcR2::term, rctx, actions);
                rpos = rctx.mark();
                rctx.reset(start);
                auto parsed = CalcR2::parse(CalcR2::term, rctx);
                parsed_flag = static_cast<bool>(parsed);
                if (parsed) {
                    from_table = parsed.reduce(actions);
                }
            } else {
                reference = RefCalcR2::parse(RefCalcR2::factor, lctx, ref_actions);
                lpos = lctx.mark();
                shortcut = CalcR2::parse(CalcR2::factor, rctx, actions);
                rpos = rctx.mark();
                rctx.reset(start);
                auto parsed = CalcR2::parse(CalcR2::factor, rctx);
                parsed_flag = static_cast<bool>(parsed);
                if (parsed) {
                    from_table = parsed.reduce(actions);
                }
            }

            CHECK(shortcut.has_value() == reference.has_value());
            if (reference && shortcut) {
                CHECK(*shortcut == *reference);
                CHECK(from_table == *reference);
                CHECK(parsed_flag);
            }
            CHECK(rpos == lpos);
            CHECK(parsed_flag == shortcut.has_value());
            ++cases;
        }
    }
    CHECK(cases == 3600u);
}

TEST_CASE("recognition R2: separated list call modes and priority")
{
    {
        std::string src = "11,22,3";
        DiagCtx ctx{src};
        CalcTyped actions;
        auto v = CalcR2::parse(CalcR2::list, ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 36); // 11 + 22 + 3 via 1-vector reduce
        CHECK(ctx.mark() == src.size());

        ctx.reset(0);
        auto parsed = CalcR2::parse(CalcR2::list, ctx);
        REQUIRE(static_cast<bool>(parsed));
        CHECK(parsed.root().body_count() > 0);
        CHECK(parsed.reduce(actions) == 36);

        ctx.reset(0);
        auto empty_reduce_table = CalcR2::parse(CalcR2::list, ctx);
        CHECK(empty_reduce_table);
    }
    {
        std::string src = "5,6,7";
        DiagCtx ctx{src};
        BothSepActions both;
        auto v = CalcR2::parse(CalcR2::sep_pair, ctx, both);
        REQUIRE(v.has_value());
        CHECK(*v == 5000); // normal (first, rest) overload wins over 1-vector

        ctx.reset(0);
        SepOnlyActions sep_only;
        auto v2 = CalcR2::parse(CalcR2::sep_pair, ctx, sep_only);
        REQUIRE(v2.has_value());
        CHECK(*v2 == 18 + 77); // 5+6+7 + 77 via separated-list fallback
    }
    {
        // Empty list still passes one empty vector to 1-vector reduce (never happens for
        // min 1 shape: here minimum is 1 so empty input fails without calling Actions).
        std::string src = "";
        DiagCtx ctx{src};
        CalcTyped actions;
        int called = 0;
        struct CountingActions
        {
            struct NumberReducer
            {
                int* calls;
                long long operator()(peg::Span, const std::vector<char>&)
                {
                    ++*calls;
                    return 0;
                }
            };
            struct ListReducer
            {
                int* calls;
                long long operator()(peg::Span, std::vector<long long>)
                {
                    ++*calls;
                    return 0;
                }
            };
            int* calls;
            NumberReducer reducer(CalcR2::number_tag) { return {calls}; }
            ListReducer reducer(CalcR2::list_tag) { return {calls}; }
        } counting{&called};
        auto v = CalcR2::parse(CalcR2::list, ctx, counting);
        CHECK_FALSE(v.has_value());
        CHECK(called == 0); // recognition failed: no Actions run at all
        (void)actions;
    }
}

// ---------------------------------------------------------------------------
// Shapes: tuple child, nested seq wrapper, anchors, commit wrapper, void rules, leaves.
// ---------------------------------------------------------------------------

struct ShapeG : peg::grammar<ShapeG>
{
    RULE(num) { return +tok(digit); };
    RULE(pair_r, std::tuple<long long, long long>) { return num >> ch(',') >> num; };
    RULE(use_tuple) { return pair_r >> tok_lit("..") >> -(num); };
    RULE(nested_wrap) { return commit(num >> ch(',') >> num) >> tok(';'); };
    RULE(anchor_long, long long) { return num; };
    RULE(anchor_parent) { return anchor_long >> ch(',') >> num; };
    RULE(lex_wrap) { return (num >> ch(',') >> num); };
    RULE(match_leaf)
    {
        return matcher([](auto& c, peg::Span at) -> std::optional<peg::Span> {
            if (at.start < c.input_size() && c.at(at.start) == '@') {
                return peg::Span{at.start, at.start + 1};
            }
            return std::nullopt;
        });
    };
    PEG_START(use_tuple);
};

struct ShapeActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct PairReducer
    {
        std::tuple<long long, long long> operator()(peg::Span, long long a, long long b)
        {
            return {a, b};
        }
    };
    struct UseTupleReducer
    {
        long long operator()(peg::Span,
                             std::tuple<long long, long long> t,
                             peg::Span lit_sp,
                             std::optional<long long> opt_v)
        {
            long long sum = std::get<0>(t) * 1000 + std::get<1>(t) * 100;
            sum += static_cast<long long>(lit_sp.end - lit_sp.start) * 10;
            if (opt_v) {
                sum += *opt_v;
            }
            return sum;
        }
    };
    struct NestedWrapReducer
    {
        long long operator()(peg::Span, std::tuple<long long, long long> pair_v, char sep)
        {
            return std::get<0>(pair_v) * 100 + std::get<1>(pair_v) * 10 + (sep == ';' ? 3 : 0);
        }
    };
    // Anchor RULE(anchor_long, long long) converts int Reducer result to long long.
    struct AnchorLongReducer
    {
        int operator()(peg::Span, long long n) { return static_cast<int>(n + 1); }
    };
    struct AnchorParentReducer
    {
        long long operator()(peg::Span, long long a, long long b) { return a * 1000 + b; }
    };
    struct LexWrapReducer
    {
        long long operator()(peg::Span, long long a, long long b) { return a * 10 + b; }
    };
    struct MatchLeafReducer
    {
        long long operator()(peg::Span, peg::Span leaf_sp)
        {
            return static_cast<long long>(leaf_sp.end - leaf_sp.start) * 7;
        }
    };

    NumReducer reducer(ShapeG::num_tag) { return {}; }
    PairReducer reducer(ShapeG::pair_r_tag) { return {}; }
    UseTupleReducer reducer(ShapeG::use_tuple_tag) { return {}; }
    NestedWrapReducer reducer(ShapeG::nested_wrap_tag) { return {}; }
    AnchorLongReducer reducer(ShapeG::anchor_long_tag) { return {}; }
    AnchorParentReducer reducer(ShapeG::anchor_parent_tag) { return {}; }
    LexWrapReducer reducer(ShapeG::lex_wrap_tag) { return {}; }
    MatchLeafReducer reducer(ShapeG::match_leaf_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<ShapeG, ShapeG::use_tuple_tag, ShapeActions, DiagCtx>);

TEST_CASE("recognition R2: typed leaf, tuple child, anchor and wrapper shapes")
{
    ShapeActions actions;
    {
        std::string src = "1,2..34";
        DiagCtx ctx{src};
        auto v = ShapeG::parse(ctx, actions);
        REQUIRE(v.has_value());
        // (1*1000 + 2*100) + 2*10 + 34 = 1254
        CHECK(*v == 1254);
    }
    {
        std::string src = "7,8..";
        DiagCtx ctx{src};
        auto v = ShapeG::parse(ShapeG::use_tuple, ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 7820); // (7000 + 800) + 20 + 0 (optional absent)
    }
    {
        std::string src = "3,4;";
        DiagCtx ctx{src};
        auto v = ShapeG::parse(ShapeG::nested_wrap, ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 343); // 300 + 40 + 3
        ctx.reset(0);
        auto p = ShapeG::parse(ShapeG::nested_wrap, ctx);
        REQUIRE(static_cast<bool>(p));
        CHECK(p.reduce(actions) == 343);
    }
    {
        std::string src = "8,9";
        DiagCtx ctx{src};
        auto v = ShapeG::parse(ShapeG::anchor_parent, ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 9009); // anchor reduce returned 9 (int) -> long long 9, *1000 + 9
    }
    {
        std::string src = "6,7";
        DiagCtx ctx{src};
        auto v = ShapeG::parse(ShapeG::lex_wrap, ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 67);
    }
    {
        std::string src = "@";
        DiagCtx ctx{src};
        auto v = ShapeG::parse(ShapeG::match_leaf, ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 7);
        CHECK(ctx.mark() == 1u);
    }
}

// Token input: tok leaf yields Ctx::value_type (not guessed char), and partial match from k.
struct TokenElem
{
    int id = 0;
    int payload = 0;
};

struct TokG : peg::grammar<TokG>
{
    static constexpr auto t_is(int id) { return peg::tok_is<TokenElem, int>{id}; }
    RULE(one) { return tok(t_is(7)) >> t_is(8); };
    PEG_START(one);
};

struct TokTyped
{
    struct OneReducer
    {
        TokenElem operator()(peg::Span, TokenElem got, peg::Span rule_sp)
        {
            (void)rule_sp;
            return got;
        }
    };
    OneReducer reducer(TokG::one_tag) { return {}; }
};

TEST_CASE("recognition R2: token Context leaf value and partial match span")
{
    std::vector<TokenElem> tokens{{7, 42}, {8, 99}, {9, 13}};
    peg::Context<TokenElem, void, peg::diag_none> ctx{tokens};
    ctx.reset(0);
    TokTyped act;
    auto v = TokG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(v->id == 7);
    CHECK(v->payload == 42);
    CHECK(ctx.mark() == 2u); // partial match: stops after first two tokens

    auto p = TokG::parse(ctx);
    CHECK_FALSE(static_cast<bool>(p)); // ctx is at position 2 (token id 9, not 7)

    ctx.reset(0);
    auto parsed = TokG::parse(TokG::one, ctx);
    REQUIRE(static_cast<bool>(parsed));
    CHECK(parsed.root().span().start == 0u);
    CHECK(parsed.root().span().end == 2u);
    CHECK(parsed.reduce(act).payload == 42);
    CHECK(ctx.mark() == 2u);
}

// Void typed rules: side-effect reduce returning void, R = void shortcut returns bool.
struct VoidG : peg::grammar<VoidG>
{
    RULE(side) { return lit("go"); };
    RULE(num) { return +tok(digit); };
    RULE(both) { return side >> num >> side; };
    PEG_START(both);
};

struct VoidActions
{
    struct SideReducer
    {
        std::vector<int>* log;
        void operator()(peg::Span sp) { log->push_back(static_cast<int>(sp.start)); }
    };
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct BothReducer
    {
        std::vector<int>* log;
        long long operator()(peg::Span, long long n)
        {
            log->push_back(1000 + static_cast<int>(n));
            return n * 2;
        }
    };

    std::vector<int>* log;
    SideReducer reducer(VoidG::side_tag) { return {log}; }
    NumReducer reducer(VoidG::num_tag) { return {}; }
    BothReducer reducer(VoidG::both_tag) { return {log}; }
};

static_assert(
    std::is_same_v<decltype(peg::detail::reducer_seed_box<VoidActions, VoidG::side_tag>()),
                   peg::detail::box<void>>);

static_assert(peg::TypedRuleFor<VoidG, VoidG::side_tag, VoidActions, DiagCtx>);
static_assert(
    std::is_void_v<peg::rule_semantic_value_t<VoidG, VoidG::side_tag, VoidActions, DiagCtx>>);

TEST_CASE("recognition R2: void typed rules and void shortcut return bool")
{
    std::vector<int> log;
    VoidActions act{&log};
    std::string src = "go42go!";
    DiagCtx ctx{src};

    static_assert(
        std::is_same_v<decltype(VoidG::parse(
                           VoidG::side, std::declval<DiagCtx&>(), std::declval<VoidActions&>())),
                       bool>);
    const bool ok = VoidG::parse(VoidG::side, ctx, act);
    CHECK(ok);
    CHECK(log == std::vector<int>{0});

    log.clear();
    ctx.reset(0);
    auto v = VoidG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 84);
    CHECK(log ==
          std::vector<int>{0, 4, 1042}); // post-order: both reduce runs after child side rules

    log.clear();
    ctx.reset(0);
    auto parsed = VoidG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    const long long reduced = parsed.reduce(act);
    CHECK(reduced == 84);
    CHECK(log ==
          std::vector<int>{0, 4, 1042}); // post-order: both reduce runs after child side rules

    log.clear();
    ctx.reset(0);
    auto side_parsed = VoidG::parse(VoidG::side, ctx);
    REQUIRE(static_cast<bool>(side_parsed));
    static_assert(std::is_void_v<decltype(side_parsed.reduce(act))>);
    side_parsed.reduce(act);
    CHECK(log == std::vector<int>{0});

    // Empty failure result reduce throws logic_error (does not require default R).
    VoidG::side_tag tag{};
    (void)tag;
    peg::ParseResult<VoidG, VoidG::num_tag, DiagCtx> empty_result;
    ShapeActions unused_sa;
    (void)unused_sa;
    CHECK_THROWS_AS(empty_result.reduce(act), std::logic_error);
}

// Non-default-constructible move-only result type.
struct NoDef
{
    std::unique_ptr<int> p;
    explicit NoDef(int v) : p{std::make_unique<int>(v)} {}
    NoDef() = delete;
    NoDef(const NoDef&) = delete;
    NoDef& operator=(const NoDef&) = delete;
    NoDef(NoDef&&) noexcept = default;
    NoDef& operator=(NoDef&&) noexcept = default;
};

struct NdG : peg::grammar<NdG>
{
    RULE(one) { return +tok(digit); };
    PEG_START(one);
};

struct NdActions
{
    struct OneReducer
    {
        NoDef operator()(peg::Span, const std::vector<char>& d)
        {
            return NoDef{static_cast<int>(d.size())};
        }
    };
    OneReducer reducer(NdG::one_tag) { return {}; }
};

TEST_CASE("recognition R2: move-only non-default-constructible typed result")
{
    std::string src = "12345";
    DiagCtx ctx{src};
    NdActions act;
    auto opt = NdG::parse(ctx, act);
    REQUIRE(opt.has_value());
    CHECK(*opt->p == 5);

    ctx.reset(0);
    auto p = NdG::parse(ctx);
    REQUIRE(static_cast<bool>(p));
    NoDef v = p.reduce(act);
    CHECK(*v.p == 5);

    peg::ParseResult<NdG, NdG::one_tag, DiagCtx> empty_result;
    CHECK_THROWS_AS(empty_result.reduce(act), std::logic_error);
}

// ---------------------------------------------------------------------------
// seal: reachable closure only, shared subtrees, remapped non-zero root, flags.
// ---------------------------------------------------------------------------

struct SealG : peg::grammar<SealG>
{
    RULE(sub) { return tok(digit); };
    RULE(junk) { return tok(digit) >> tok(digit); };
    RULE(bad) { return junk >> lit("zz"); };
    RULE(zero) { return eps; };
    RULE(root) { return bad | (sub >> sub >> zero >> zero); };
    PEG_START(root);
};

struct SealActions
{
    struct SubReducer
    {
        long long operator()(peg::Span, char c) { return c - '0'; }
    };
    struct JunkReducer
    {
        long long operator()(peg::Span, char a, char b)
        {
            (void)a;
            (void)b;
            return 0;
        }
    };
    struct BadReducer
    {
        long long operator()(peg::Span) { return 0; }
    };
    struct ZeroReducer
    {
        int* zero_calls;
        long long operator()(peg::Span)
        {
            ++*zero_calls;
            return 9;
        }
    };
    struct RootReducer
    {
        long long operator()(peg::Span, long long a, long long b, long long z1, long long z2)
        {
            // Root body is alternation: winner branch has 4 non-void rule_ref children.
            return a * 1000 + b * 100 + z1 * 10 + z2;
        }
    };

    int* zero_calls;
    SubReducer reducer(SealG::sub_tag) { return {}; }
    JunkReducer reducer(SealG::junk_tag) { return {}; }
    BadReducer reducer(SealG::bad_tag) { return {}; }
    ZeroReducer reducer(SealG::zero_tag) { return {zero_calls}; }
    RootReducer reducer(SealG::root_tag) { return {}; }
};

// Root winner branch is alt inside seq: SealActions root overload above receives branch args
// for root's winning branch (sub, sub, zero, zero) -> 4 positional args after Span.

TEST_CASE("recognition R2: seal drops speculative entries, keeps shared bodies and root identity")
{
    std::string src = "12abc";
    DiagCtx ctx{src};

    // Inspect working table directly via internal entry for pre-seal comparisons.
    RecognitionTable work;
    REQUIRE(
        peg::detail::rec::recognize_into_table<SealG, SealG::root_tag, DiagCtx, true>(ctx, work));
    CHECK(work.memo_buckets().size() > 0);
    CHECK(work.invariants_hold());
    const std::size_t work_entries = work.entry_count();
    CHECK(work_entries == 6u); // root, failed bad, speculative junk, 2 sub, 1 shared zero

    EntryRef sub0_ref = EntryRef::nil();
    const RecognitionTable& cwork = work;
    for (std::size_t i = 0; i < cwork.entry_count(); ++i) {
        const EntryView ev = cwork.view(EntryRef{i});
        if (ev.rule() == grammar_rule_id<SealG, SealG::sub_tag>() && ev.source_begin() == 0) {
            sub0_ref = ev.ref();
        }
    }
    REQUIRE(!sub0_ref.is_nil());
    const EntryRef root_before = work.root_ref();
    CHECK(root_before.value() == 0u); // root entry was opened first in working table

    RecognitionTable sealed = std::move(work).seal(root_before);
    CHECK(sealed.invariants_hold());
    CHECK(sealed.memo_buckets().size() == 0u);
    CHECK(sealed.open_rule_count() == 0u);
    CHECK(sealed.scratch_size() == 0u);
    CHECK(sealed.scope_depth() == 0u);
    CHECK(sealed.entry_count() < work_entries);
    CHECK(sealed.entry_count() == 4u); // root + 2 sub + 1 shared zero entry

    int junk_or_bad = 0;
    for (std::size_t i = 0; i < sealed.entry_count(); ++i) {
        const EntryView ev = sealed.view(EntryRef{i});
        CHECK(ev.status() == MatchStatus::match);
        CHECK(!has_flag(sealed.entries()[i].flags, EntryFlags::memo_linked));
        if (ev.rule() == grammar_rule_id<SealG, SealG::junk_tag>() ||
            ev.rule() == grammar_rule_id<SealG, SealG::bad_tag>()) {
            ++junk_or_bad;
        }
    }
    CHECK(junk_or_bad == 0);

    const EntryView sealed_root = sealed.view(sealed.root_ref());
    CHECK(sealed_root.valid());
    CHECK(sealed_root.span().start == 0u);
    CHECK(sealed_root.span().end == 2u);
    CHECK(sealed_root.body_count() == 5u); // 1 choice header + 4 child items

    const EntryView body_root = sealed_root;
    // Locate child items in body.
    std::vector<EntryRef> child_refs;
    for (const BodyItem& item : body_root.body()) {
        if (item.kind() == BodyItemKind::child) {
            child_refs.push_back(item.child_ref());
        }
    }
    REQUIRE(child_refs.size() == 4u);
    CHECK(child_refs[2] == child_refs[3]); // two references to the shared zero entry

    ctx.reset(0);
    auto parsed = SealG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    int zero_calls = 0;
    SealActions sa{&zero_calls};
    CHECK(parsed.reduce(sa) == 1299);
    CHECK(zero_calls == 2); // one per reference position on accepted path
    CHECK(parsed.root().rule() == grammar_rule_id<SealG, SealG::root_tag>());

    // Seal a non-root child entry directly (root old index != 0).
    RecognitionTable work2;
    ctx.reset(0);
    REQUIRE(
        peg::detail::rec::recognize_into_table<SealG, SealG::root_tag, DiagCtx, true>(ctx, work2));
    EntryRef child_target = EntryRef::nil();
    for (const BodyItem& item : work2.root().body()) {
        if (item.kind() == BodyItemKind::child) {
            child_target = item.child_ref();
            break;
        }
    }
    REQUIRE(!child_target.is_nil());
    CHECK(child_target.value() != 0u);
    const Span child_span = work2.view(child_target).span();
    RecognitionTable child_sealed = std::move(work2).seal(child_target);
    CHECK(child_sealed.invariants_hold());
    CHECK(child_sealed.root_ref() == child_sealed.root().ref());
    CHECK(child_sealed.root().span().start == child_span.start);
    CHECK(child_sealed.root().span().end == child_span.end);
    CHECK(child_sealed.root().rule() == grammar_rule_id<SealG, SealG::sub_tag>());

    // Invalid seal arguments.
    RecognitionTable work3;
    CHECK_THROWS_AS(std::move(work3).seal(EntryRef::nil()), std::out_of_range);
    RecognitionTable fail_table;
    std::string bad_src = "xyz";
    DiagCtx bctx{bad_src};
    CHECK_FALSE(peg::detail::rec::recognize_into_table<SealG, SealG::root_tag, DiagCtx, true>(
        bctx, fail_table));
    REQUIRE(fail_table.entry_count() > 0u);
    CHECK_THROWS_AS(std::move(fail_table).seal(EntryRef{0}), std::invalid_argument);
}

// ---------------------------------------------------------------------------
// Memo and predicates: Actions only on accepted path reference positions.
// ---------------------------------------------------------------------------

struct MemoActG : peg::grammar<MemoActG>
{
    RULE(dig) { return tok(digit); };
    RULE(top) { return &(dig >> dig) >> dig >> dig; };
    PEG_START(top);
};

struct CountDigActions
{
    struct DigReducer
    {
        int* calls;
        long long operator()(peg::Span sp, char c)
        {
            ++*calls;
            return static_cast<long long>((sp.start + 1) * 100 + (c - '0'));
        }
    };
    struct TopReducer
    {
        long long operator()(peg::Span, long long a, long long b) { return a * 10000 + b; }
    };

    int* calls;
    DigReducer reducer(MemoActG::dig_tag) { return {calls}; }
    TopReducer reducer(MemoActG::top_tag) { return {}; }
};

TEST_CASE("recognition R2: memo entries from predicates reduce once per accepted reference")
{
    std::string src = "57";
    DiagCtx ctx{src};
    int calls = 0;
    CountDigActions act{&calls};
    auto v = MemoActG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(calls == 2); // two child references on accepted body, despite memo reuse
    // pos 0 dig -> 105, pos 1 dig -> 207
    CHECK(*v == 105 * 10000 + 207);

    ctx.reset(0);
    calls = 0;
    auto p = MemoActG::parse(ctx);
    REQUIRE(static_cast<bool>(p));
    CHECK(calls == 0); // G::parse(ctx) never runs Actions
    CHECK(p.reduce(act) == 105 * 10000 + 207);
    CHECK(calls == 2);
}

// ---------------------------------------------------------------------------
// Typed exceptions: exact propagation, reverse destruction, table reuse.
// ---------------------------------------------------------------------------

struct BoomError
{
    const char* msg;
};

struct TBox
{
    static int alive;
    static int serial;
    static std::vector<int> log_ids;
    int id;

    explicit TBox(int /*value*/) : id{serial++} { ++alive; }
    TBox() : id{serial++} { ++alive; }
    TBox(const TBox&) = delete;
    TBox& operator=(const TBox&) = delete;
    TBox(TBox&& other) noexcept : id{other.id}
    {
        other.id = -1;
        ++alive;
    }
    TBox& operator=(TBox&&) = delete;
    ~TBox()
    {
        --alive;
        if (id >= 0) {
            log_ids.push_back(id);
        }
    }
};

int TBox::alive = 0;
int TBox::serial = 0;
std::vector<int> TBox::log_ids;

struct TrackG : peg::grammar<TrackG>
{
    RULE(leafv) { return +tok(digit); };
    RULE(add) { return leafv >> ch(',') >> leafv; };
    RULE(sum) { return add >> ch(';') >> add; };
    PEG_START(sum);
};

struct TrackGood
{
    struct LeafReducer
    {
        TBox operator()(peg::Span, const std::vector<char>&) { return TBox{1}; }
    };
    struct AddReducer
    {
        TBox operator()(peg::Span, TBox a, TBox b)
        {
            (void)b;
            return a;
        }
    };
    struct SumReducer
    {
        TBox operator()(peg::Span, TBox a, TBox b)
        {
            (void)b;
            return a;
        }
    };

    LeafReducer reducer(TrackG::leafv_tag) { return {}; }
    AddReducer reducer(TrackG::add_tag) { return {}; }
    SumReducer reducer(TrackG::sum_tag) { return {}; }
};

struct TrackThrowAtSum
{
    struct LeafReducer
    {
        TBox operator()(peg::Span, const std::vector<char>&) { return TBox{1}; }
    };
    struct AddReducer
    {
        TBox operator()(peg::Span, TBox a, TBox b)
        {
            (void)b;
            return a;
        }
    };
    struct SumReducer
    {
        bool* enable;
        TBox operator()(peg::Span, TBox a, TBox b)
        {
            (void)b;
            if (*enable) {
                throw BoomError{"sum-action-boom"};
            }
            return a;
        }
    };

    bool* enable;
    LeafReducer reducer(TrackG::leafv_tag) { return {}; }
    AddReducer reducer(TrackG::add_tag) { return {}; }
    SumReducer reducer(TrackG::sum_tag) { return {enable}; }
};

TEST_CASE(
    "recognition R2: typed action exceptions destroy values in reverse and leave table reusable")
{
    TBox::log_ids.clear();
    TBox::serial = 0;
    CHECK(TBox::alive == 0);

    std::string src = "1,2;3,4";
    DiagCtx ctx{src};
    auto parsed = TrackG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));

    bool enable = true;
    TrackThrowAtSum throwing{&enable};
    try {
        (void)parsed.reduce(throwing);
        CHECK(false); // must throw
    } catch (const BoomError& e) {
        CHECK(std::string(e.msg) == "sum-action-boom");
    }
    CHECK(TBox::alive == 0);
    {
        std::set<int> seen{TBox::log_ids.begin(), TBox::log_ids.end()};
        CHECK(seen.size() == TBox::log_ids.size());
        CHECK(!TBox::log_ids.empty());
    }

    TBox::log_ids.clear();
    TBox::serial = 0;
    {
        TrackGood good;
        TBox out = parsed.reduce(good);
        CHECK(out.id >= 0);
        CHECK(TBox::alive == 1); // only `out` remains alive outside reduction temporaries
    }
    CHECK(TBox::alive == 0);
    CHECK(TBox::log_ids.size() == 4u); // four logical leaf TBox values, each logged once

    // Shortcut exception path also cleans up all constructed values and propagates original type.
    TBox::log_ids.clear();
    TBox::serial = 0;
    enable = true;
    ctx.reset(0);
    CHECK_THROWS_AS((void)TrackG::parse(ctx, throwing), BoomError);
    CHECK(TBox::alive == 0);
}

struct SimpleFixedActions
{
    using value_type = int;
    template<class E>
    int leaf(peg::ActionContext&, peg::Span)
    {
        return 1;
    }
    int make_list(peg::ActionContext&, peg::ArgRange<int> r) { return static_cast<int>(r.size()); }
    template<class Tag>
    int reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<int> r)
    {
        return static_cast<int>(r.size()) + 1;
    }
};

TEST_CASE("recognition R2: one sealed table serves multiple consumers and moves safely")
{
    std::string src = "4+5*6-2";
    DiagCtx ctx{src};
    auto parsed = CalcR2::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    CHECK(parsed.view().size() > 1u);

    CalcTyped calc_act;
    IrTyped ir_act;
    const long long expected_num = 4 + 5 * 6 - 2;
    CHECK(parsed.reduce(calc_act) == expected_num);

    // Shortcut for IR gives same string as table reduce for IR.
    ctx.reset(0);
    auto ir_shortcut = CalcR2::parse(CalcR2::expr, ctx, ir_act);
    REQUIRE(ir_shortcut.has_value());
    CHECK(parsed.reduce(ir_act) == *ir_shortcut);

    // Fixed value_type consumer on the same sealed table.
    SimpleFixedActions fixed_act;
    const int fixed_table_value = parsed.reduce(fixed_act);
    ctx.reset(0);
    auto fixed_shortcut2 = CalcR2::parse(ctx, fixed_act);
    REQUIRE(fixed_shortcut2.has_value());
    CHECK(fixed_table_value == *fixed_shortcut2);
    CHECK(parsed.reduce(calc_act) == expected_num); // independent of other backends

    // Explicit rule entry via G::parse(rule, ctx) always keeps that rule's entry as root.
    ctx.reset(0);
    auto list_parsed = CalcR2::parse(CalcR2::number, ctx);
    REQUIRE(static_cast<bool>(list_parsed));
    CHECK(list_parsed.root().rule() == grammar_rule_id<CalcR2, CalcR2::number_tag>());
    CHECK(list_parsed.reduce(calc_act) == 4);

    // Move ParseResult: EntryRef and pre-move views remain valid on the moved-to object.
    const EntryRef root_ref_before = parsed.root().ref();
    const peg::EntryView root_view_before = parsed.root();
    auto moved = std::move(parsed);
    CHECK(moved.root().ref() == root_ref_before);
    CHECK(root_view_before.span().start == moved.root().span().start);
    CHECK(root_view_before.span().end == moved.root().span().end);
    CHECK(moved.table().invariants_hold());
    CHECK(moved.reduce(calc_act) == expected_num);
}

// Reducer static seed priority and interaction with RULE(name, T) anchors.
struct SeedPrioG : peg::grammar<SeedPrioG>
{
    RULE(num) { return +tok(digit); };
    RULE(anchored, int) { return num; };
    RULE(unanchored) { return num >> ch('+') >> num; };
    PEG_START(unanchored);
};

struct SeedPrioActions
{
    struct NumReducer
    {
        using result_type = long long;
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    // result_type seed is short, but RULE(anchored, int) declared anchor must win.
    struct AnchorReducer
    {
        using result_type = short;
        short operator()(peg::Span, long long n) { return static_cast<short>(n); }
    };
    struct UnanchoredReducer
    {
        long long operator()(peg::Span, long long a, long long b) { return a + b; }
    };

    NumReducer reducer(SeedPrioG::num_tag) { return {}; }
    AnchorReducer reducer(SeedPrioG::anchored_tag) { return {}; }
    UnanchoredReducer reducer(SeedPrioG::unanchored_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<SeedPrioG, SeedPrioG::unanchored_tag, SeedPrioActions, DiagCtx>);
static_assert(
    std::is_same_v<
        peg::rule_semantic_value_t<SeedPrioG, SeedPrioG::anchored_tag, SeedPrioActions, DiagCtx>,
        int>);
static_assert(
    std::is_same_v<
        peg::rule_semantic_value_t<SeedPrioG, SeedPrioG::unanchored_tag, SeedPrioActions, DiagCtx>,
        long long>);
// Both reachable rules (num, unanchored) carry static seeds, so relaxation adds
// nothing to Map (seeds never enter Map).
static_assert(
    std::is_same_v<
        typename peg::detail::
            InferenceData<SeedPrioG, SeedPrioG::unanchored_tag, DiagCtx, SeedPrioActions>::map,
        peg::detail::typelist<>>);

TEST_CASE("recognition R2: Reducer seed priority and anchor precedence")
{
    std::string src = "3+4";
    DiagCtx ctx{src};
    SeedPrioActions act;
    auto v = SeedPrioG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 7); // unanchored branch args resolve num via seed long long -> 3 + 4

    ctx.reset(0);
    auto p = SeedPrioG::parse(SeedPrioG::unanchored, ctx);
    REQUIRE(static_cast<bool>(p));
    CHECK(p.reduce(act) == 7);

    ctx.reset(0);
    auto anchored_v = SeedPrioG::parse(SeedPrioG::anchored, ctx, act);
    REQUIRE(anchored_v.has_value());
    static_assert(std::is_same_v<std::remove_cvref_t<decltype(*anchored_v)>, int>);
    CHECK(*anchored_v == 3); // anchor int wins over short seed at runtime too
}

struct PEG_GRAMMAR(MacroCalc)
{
    RULE(number, long long) { return +tok(digit); };
    PEG_START(number);
};

struct LegacyNumActionsForMacro
{
    struct NumReducer
    {
        using result_type = long long;
        long long operator()(peg::Span, const std::vector<char>& digits) const
        {
            long long n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    NumReducer reducer(MacroCalc::number_tag) { return {}; }
};

TEST_CASE("recognition R2: PEG_GRAMMAR macro types expose the six public entries")
{
    using MacroCtx = peg::Context<char>;
    using MacroActs = LegacyNumActionsForMacro;

    static_assert(std::is_same_v<decltype(MacroCalc::parse(std::declval<MacroCtx&>())),
                                 peg::ParseResult<MacroCalc, MacroCalc::number_tag, MacroCtx>>);
    static_assert(
        std::is_same_v<decltype(MacroCalc::parse(MacroCalc::number, std::declval<MacroCtx&>())),
                       peg::ParseResult<MacroCalc, MacroCalc::number_tag, MacroCtx>>);

    std::string src = "27+1";
    MacroCtx ctx{src};
    MacroActs act;
    auto p = MacroCalc::parse(ctx);
    REQUIRE(static_cast<bool>(p));
    CHECK(p.reduce(act) == 27);
    CHECK(ctx.mark() == 2u);

    ctx.reset(0);
    auto p2 = MacroCalc::parse(MacroCalc::number, ctx);
    REQUIRE(static_cast<bool>(p2));
    CHECK(p2.reduce(act) == 27);

    ctx.reset(0);
    auto opt = MacroCalc::parse(ctx, act);
    REQUIRE(opt.has_value());
    CHECK(*opt == 27);
    CHECK(ctx.mark() == 2u);

    ctx.reset(0);
    auto opt2 = MacroCalc::parse(MacroCalc::number, ctx, act);
    REQUIRE(opt2.has_value());
    CHECK(*opt2 == 27);
    ctx.reset(0);
    CHECK(MacroCalc::recognize(ctx));
    ctx.reset(0);
    CHECK(MacroCalc::recognize(MacroCalc::number, ctx));
    CHECK(ctx.mark() == 2u);
}

// ---------------------------------------------------------------------------
// Single-entry reducer(Tag{}) API: seeds, transparent/void behavior, value
// categories, selected-mode verification and root short-circuit regressions.
// ---------------------------------------------------------------------------

// 1. Pure type-parameter cycle isomorphic to Lua pow_exp / unop_exp.
struct PNode
{
    int val = 0;
};

struct PowUnopG : peg::grammar<PowUnopG>
{
    RULE(simple) { return +tok(digit); };
    RULE(pow_exp) { return simple >> -(tok(ch('^')) >> unop_exp); };
    RULE(unop_exp) { return *tok(ch('-')) >> pow_exp; };
    RULE(wrap) { return simple; };
    PEG_START(pow_exp);
};

struct SimplePNodeReducer
{
    PNode operator()(peg::Span, const std::vector<char>& d)
    {
        int n = 0;
        for (char c : d) {
            n = n * 10 + (c - '0');
        }
        return PNode{n};
    }
};

// Form A: named Reducers. PowReducer has no result_type (single explicit-return
// operator() extracted); UnopReducer uses local result_type.
struct PowUnopActionsA
{
    struct PowReducer
    {
        PNode operator()(peg::Span, PNode lhs, std::optional<std::tuple<char, PNode>> rhs)
        {
            return rhs ? PNode{lhs.val * std::get<1>(*rhs).val} : lhs;
        }
    };
    struct UnopReducer
    {
        using result_type = PNode;
        PNode operator()(peg::Span, std::vector<char> ops, PNode operand)
        {
            return PNode{static_cast<int>(ops.size()) * 100 + operand.val};
        }
    };

    SimplePNodeReducer reducer(PowUnopG::simple_tag) { return {}; }
    PowReducer reducer(PowUnopG::pow_exp_tag) { return {}; }
    UnopReducer reducer(PowUnopG::unop_exp_tag) { return {}; }
};

// Form B: one template<class Tag> auto reducer(Tag) returning explicit-return
// lambdas; tags without a branch return void (no Reducer -> transparent).
struct PowUnopActionsB
{
    int pow_calls = 0;

    template<class Tag>
    auto reducer(Tag)
    {
        if constexpr (std::is_same_v<Tag, PowUnopG::pow_exp_tag>) {
            return
                [this](peg::Span, PNode lhs, std::optional<std::tuple<char, PNode>> rhs) -> PNode {
                    ++pow_calls;
                    return rhs ? PNode{lhs.val * std::get<1>(*rhs).val} : lhs;
                };
        } else if constexpr (std::is_same_v<Tag, PowUnopG::unop_exp_tag>) {
            return [](peg::Span, std::vector<char> ops, PNode operand) -> PNode {
                return PNode{static_cast<int>(ops.size()) * 100 + operand.val};
            };
        } else if constexpr (std::is_same_v<Tag, PowUnopG::simple_tag>) {
            return [](peg::Span, const std::vector<char>& d) -> PNode {
                int n = 0;
                for (char c : d) {
                    n = n * 10 + (c - '0');
                }
                return PNode{n};
            };
        }
    }
};

// Negative control: templated operator() Reducers without result_type give no
// static seed, so neither cycle rule can compute its branch Args... first.
struct LatePowUnopActions
{
    struct LatePowReducer
    {
        template<class A, class B>
        PNode operator()(peg::Span, A, B);
    };
    struct LateUnopReducer
    {
        template<class A, class B>
        PNode operator()(peg::Span, A, B);
    };

    SimplePNodeReducer reducer(PowUnopG::simple_tag) { return {}; }
    LatePowReducer reducer(PowUnopG::pow_exp_tag) { return {}; }
    LateUnopReducer reducer(PowUnopG::unop_exp_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::pow_exp_tag, PowUnopActionsA, DiagCtx>);
static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::unop_exp_tag, PowUnopActionsA, DiagCtx>);
static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::wrap_tag, PowUnopActionsA, DiagCtx>);
static_assert(std::is_same_v<
              peg::rule_semantic_value_t<PowUnopG, PowUnopG::pow_exp_tag, PowUnopActionsA, DiagCtx>,
              PNode>);
static_assert(
    std::is_same_v<
        peg::rule_semantic_value_t<PowUnopG, PowUnopG::unop_exp_tag, PowUnopActionsA, DiagCtx>,
        PNode>);
static_assert(std::is_same_v<
              decltype(peg::detail::reducer_seed_box<PowUnopActionsA, PowUnopG::pow_exp_tag>()),
              peg::detail::box<PNode>>);
static_assert(
    std::is_same_v<decltype(peg::detail::reducer_seed_box<PowUnopActionsA, PowUnopG::wrap_tag>()),
                   peg::detail::no_value>);

static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::pow_exp_tag, PowUnopActionsB, DiagCtx>);
static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::unop_exp_tag, PowUnopActionsB, DiagCtx>);
static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::wrap_tag, PowUnopActionsB, DiagCtx>);

static_assert(!peg::TypedRuleFor<PowUnopG, PowUnopG::pow_exp_tag, LatePowUnopActions, DiagCtx>);
static_assert(!peg::TypedRuleFor<PowUnopG, PowUnopG::unop_exp_tag, LatePowUnopActions, DiagCtx>);
static_assert(peg::TypedRuleFor<PowUnopG, PowUnopG::wrap_tag, LatePowUnopActions, DiagCtx>);

TEST_CASE("recognition R2: Reducer seeds break pure type cycles without ACT or RULE anchors")
{
    PowUnopActionsA a;
    {
        std::string src = "2^3";
        DiagCtx ctx{src};
        auto v = PowUnopG::parse(ctx, a);
        REQUIRE(v.has_value());
        CHECK(v->val == 6);
        CHECK(ctx.mark() == 3u);
    }
    {
        std::string src = "2^3";
        DiagCtx ctx{src};
        auto p = PowUnopG::parse(ctx);
        REQUIRE(static_cast<bool>(p));
        CHECK(p.reduce(a).val == 6);
    }
    {
        std::string src = "-2^3";
        DiagCtx ctx{src};
        auto v = PowUnopG::parse(PowUnopG::unop_exp, ctx, a);
        REQUIRE(v.has_value());
        CHECK(v->val == 106);
    }

    PowUnopActionsB b;
    {
        std::string src = "2^3";
        DiagCtx ctx{src};
        auto v = PowUnopG::parse(ctx, b);
        REQUIRE(v.has_value());
        CHECK(v->val == 6);
        CHECK(b.pow_calls == 2); // outer pow_exp and inner pow_exp inside unop_exp
    }
    {
        std::string src = "7";
        DiagCtx ctx{src};
        auto w = PowUnopG::parse(PowUnopG::wrap, ctx, b);
        REQUIRE(w.has_value());
        CHECK(w->val == 7);
        CHECK(b.pow_calls == 2); // wrap is transparent: pow Reducer not called
    }
}

// 2. ResultOnlyReducer on pure transparent cycles (direct root queries) and void.
struct PureTransCycleG : peg::grammar<PureTransCycleG>
{
    RULE(cyc_a) { return cyc_b >> ch('x'); };
    RULE(cyc_b) { return cyc_a; };
    PEG_START(cyc_a);
};

struct TransCycleSeedA
{
    peg::ResultOnlyReducer<long long> reducer(PureTransCycleG::cyc_a_tag) { return {}; }
};

struct TransCycleNoSeed
{};

struct TransCycleWrongSeed
{
    peg::ResultOnlyReducer<long long> reducer(PureTransCycleG::cyc_b_tag) { return {}; }
};

static_assert(
    peg::TypedRuleFor<PureTransCycleG, PureTransCycleG::cyc_a_tag, TransCycleSeedA, DiagCtx>);
static_assert(
    peg::TypedRuleFor<PureTransCycleG, PureTransCycleG::cyc_b_tag, TransCycleSeedA, DiagCtx>);
static_assert(std::is_same_v<peg::rule_semantic_value_t<PureTransCycleG,
                                                        PureTransCycleG::cyc_a_tag,
                                                        TransCycleSeedA,
                                                        DiagCtx>,
                             long long>);
static_assert(std::is_same_v<peg::rule_semantic_value_t<PureTransCycleG,
                                                        PureTransCycleG::cyc_b_tag,
                                                        TransCycleSeedA,
                                                        DiagCtx>,
                             long long>);
static_assert(
    !peg::TypedRuleFor<PureTransCycleG, PureTransCycleG::cyc_a_tag, TransCycleNoSeed, DiagCtx>);
static_assert(
    !peg::TypedRuleFor<PureTransCycleG, PureTransCycleG::cyc_b_tag, TransCycleNoSeed, DiagCtx>);
static_assert(
    peg::TypedRuleFor<PureTransCycleG, PureTransCycleG::cyc_a_tag, TransCycleWrongSeed, DiagCtx>);

struct MixedTransG : peg::grammar<MixedTransG>
{
    RULE(base) { return +tok(digit); };
    RULE(node) { return (node >> ch('x')) | base; };
    PEG_START(node);
};

struct MixedTransWrongSeed
{
    peg::ResultOnlyReducer<long long> reducer(MixedTransG::node_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<MixedTransG, MixedTransG::base_tag, MixedTransWrongSeed, DiagCtx>);
static_assert(!peg::TypedRuleFor<MixedTransG, MixedTransG::node_tag, MixedTransWrongSeed, DiagCtx>);

struct VoidCycleG : peg::grammar<VoidCycleG>
{
    RULE(v_a) { return v_b; };
    RULE(v_b) { return v_a; };
    PEG_START(v_a);
};

struct VoidCycleSeed
{
    peg::ResultOnlyReducer<void> reducer(VoidCycleG::v_a_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<VoidCycleG, VoidCycleG::v_a_tag, VoidCycleSeed, DiagCtx>);
static_assert(peg::TypedRuleFor<VoidCycleG, VoidCycleG::v_b_tag, VoidCycleSeed, DiagCtx>);
static_assert(std::is_void_v<
              peg::rule_semantic_value_t<VoidCycleG, VoidCycleG::v_a_tag, VoidCycleSeed, DiagCtx>>);
static_assert(
    std::is_same_v<decltype(peg::detail::reducer_seed_box<VoidCycleSeed, VoidCycleG::v_a_tag>()),
                   peg::detail::box<void>>);

// All VoidG rules on `both` carry static seeds (including void seed on `side`),
// so relaxation produces an empty Map and still verifies.
static_assert(peg::detail::InferenceData<VoidG, VoidG::both_tag, DiagCtx, VoidActions>::ok);
static_assert(
    std::is_same_v<
        typename peg::detail::InferenceData<VoidG, VoidG::both_tag, DiagCtx, VoidActions>::map,
        peg::detail::typelist<>>);

struct RoRunG : peg::grammar<RoRunG>
{
    RULE(child) { return +tok(digit); };
    RULE(wrap) { return child; };
    PEG_START(wrap);
};

struct RoRunActions
{
    struct ChildReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };

    int wrap_selector_calls = 0;

    ChildReducer reducer(RoRunG::child_tag) { return {}; }
    peg::ResultOnlyReducer<long long> reducer(RoRunG::wrap_tag)
    {
        ++wrap_selector_calls;
        return {};
    }
};

static_assert(peg::TypedRuleFor<RoRunG, RoRunG::wrap_tag, RoRunActions, DiagCtx>);

TEST_CASE("recognition R2: ResultOnlyReducer seeds without being called at runtime")
{
    std::string src = "123";
    DiagCtx ctx{src};
    RoRunActions act;
    auto v = RoRunG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 123);
    CHECK(act.wrap_selector_calls == 0); // wrap branch is transparent_one

    ctx.reset(0);
    auto p = RoRunG::parse(ctx);
    REQUIRE(static_cast<bool>(p));
    CHECK(p.reduce(act) == 123);
    CHECK(act.wrap_selector_calls == 0);
}

// 4. Selected-mode verification precision and selector/call value categories.
struct FlexG : peg::grammar<FlexG>
{
    RULE(num) { return +tok(digit); };
    RULE(flex) { return (num >> ch(',') >> num) | num; };
    PEG_START(flex);
};

struct FlexActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct FlexReducer
    {
        using result_type = long long;
        int* calls;

        long long operator()(peg::Span, long long a, long long b) const
        {
            ++*calls;
            return a + b;
        }
        // Never selected by any flex branch: returns double != seed, must NOT
        // be checked against seed and never called at runtime.
        double operator()(peg::Span, std::string) const { return 0.5; }
    };

    int local_calls = 0;
    int flex_selector_calls = 0;

    NumReducer reducer(FlexG::num_tag) { return {}; }
    FlexReducer reducer(FlexG::flex_tag)
    {
        ++flex_selector_calls;
        return FlexReducer{&local_calls};
    }
};

static_assert(
    peg::detail::RuleReducerInvocable<FlexActions, FlexG::flex_tag, long long, long long>);
static_assert(!peg::detail::RuleReducerInvocable<FlexActions, FlexG::flex_tag, long long>);
static_assert(peg::TypedRuleFor<FlexG, FlexG::flex_tag, FlexActions, DiagCtx>);

TEST_CASE("recognition R2: verification checks selected call mode, not unselected operator()")
{
    FlexActions act;
    {
        std::string src = "7";
        DiagCtx ctx{src};
        auto v = FlexG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 7); // transparent_one passes through long long matching seed
        CHECK(act.local_calls == 0);
        CHECK(act.flex_selector_calls == 0);
    }
    {
        std::string src = "7,8";
        DiagCtx ctx{src};
        auto v = FlexG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 15);
        CHECK(act.local_calls == 1);
        CHECK(act.flex_selector_calls == 1);
    }
}

struct StrictBadSeedG : peg::grammar<StrictBadSeedG>
{
    RULE(num) { return +tok(digit); };
    RULE(rec) { return (rec >> ch('+') >> num) | num; };
    PEG_START(rec);
};

struct StrictBadSeedActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>&) { return 1; }
    };
    struct RecReducer
    {
        using result_type = long long;
        long long operator()(peg::Span, long long n) { return n; }
        int operator()(peg::Span, long long a, long long b) { return static_cast<int>(a + b); }
    };

    NumReducer reducer(StrictBadSeedG::num_tag) { return {}; }
    RecReducer reducer(StrictBadSeedG::rec_tag) { return {}; }
};

// Binary overload is invocable for (long long, long long): branch enters reduce
// mode (not transparent fallback), so its int return mismatches long long seed.
static_assert(
    peg::detail::
        RuleReducerInvocable<StrictBadSeedActions, StrictBadSeedG::rec_tag, long long, long long>);
static_assert(std::is_same_v<peg::detail::reducer_call_result_t<StrictBadSeedActions,
                                                                StrictBadSeedG::rec_tag,
                                                                long long,
                                                                long long>,
                             int>);
static_assert(
    !peg::TypedRuleFor<StrictBadSeedG, StrictBadSeedG::rec_tag, StrictBadSeedActions, DiagCtx>);

// Selector result cvref vs Reducer operator() cvref/ref-qualifier probes.
struct VcCatG : peg::grammar<VcCatG>
{
    RULE(num) { return +tok(digit); };
    RULE(pair_v) { return num >> ch(',') >> num; };
    PEG_START(pair_v);
};

struct VcNumReducer
{
    long long operator()(peg::Span, const std::vector<char>& d)
    {
        long long n = 0;
        for (char c : d) {
            n = n * 10 + (c - '0');
        }
        return n;
    }
};

struct NonConstPairReducer
{
    int hits = 0;
    long long operator()(peg::Span, long long, long long)
    {
        ++hits;
        return 11;
    }
};

struct ConstRefSelActions
{
    NonConstPairReducer red;
    const NonConstPairReducer& reducer(VcCatG::pair_v_tag) { return red; }
    VcNumReducer reducer(VcCatG::num_tag) { return {}; }
};

struct MutRefSelActions
{
    NonConstPairReducer red;
    NonConstPairReducer& reducer(VcCatG::pair_v_tag) { return red; }
    VcNumReducer reducer(VcCatG::num_tag) { return {}; }
};

struct AmpLvalueReducer
{
    long long operator()(peg::Span, long long, long long) & { return 1; }
};

struct ByValAmpSelActions
{
    AmpLvalueReducer reducer(VcCatG::pair_v_tag) { return {}; }
    VcNumReducer reducer(VcCatG::num_tag) { return {}; }
};

struct ConstNoexReducer
{
    long long operator()(peg::Span, long long, long long) const noexcept { return 42; }
};

struct ByValConstSelActions
{
    ConstNoexReducer reducer(VcCatG::pair_v_tag) { return {}; }
    VcNumReducer reducer(VcCatG::num_tag) { return {}; }
};

struct RvArgReducer
{
    long long operator()(peg::Span, long long&& a, const long long& b) const { return a * 10 + b; }
};

struct RvArgSelActions
{
    RvArgReducer reducer(VcCatG::pair_v_tag) { return {}; }
    VcNumReducer reducer(VcCatG::num_tag) { return {}; }
};

// All probes below use 2-arg rules (or direct concept checks), so a failed
// invocable probe can never be masked by transparent_one fallback.
static_assert(
    !peg::detail::
        RuleReducerInvocable<ConstRefSelActions, VcCatG::pair_v_tag, long long, long long>);
static_assert(!peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, ConstRefSelActions, DiagCtx>);
static_assert(!peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, const ConstRefSelActions&, DiagCtx>);

static_assert(
    peg::detail::RuleReducerInvocable<MutRefSelActions, VcCatG::pair_v_tag, long long, long long>);
static_assert(peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, MutRefSelActions, DiagCtx>);
static_assert(peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, const MutRefSelActions&, DiagCtx>);

static_assert(
    !peg::detail::
        RuleReducerInvocable<ByValAmpSelActions, VcCatG::pair_v_tag, long long, long long>);
static_assert(!peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, ByValAmpSelActions, DiagCtx>);

static_assert(std::is_same_v<
              decltype(peg::detail::reducer_seed_box<ByValConstSelActions, VcCatG::pair_v_tag>()),
              peg::detail::box<long long>>);
static_assert(peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, ByValConstSelActions, DiagCtx>);

static_assert(std::is_same_v<
              peg::detail::
                  reducer_call_result_t<RvArgSelActions, VcCatG::pair_v_tag, long long, long long>,
              long long>);
static_assert(peg::TypedRuleFor<VcCatG, VcCatG::pair_v_tag, RvArgSelActions, DiagCtx>);

TEST_CASE("recognition R2: selector cvref and Reducer operator() value categories match runtime")
{
    {
        std::string src = "2,3";
        DiagCtx ctx{src};
        MutRefSelActions act;
        auto p = VcCatG::parse(ctx);
        REQUIRE(static_cast<bool>(p));
        CHECK(p.reduce(act) == 11);
        CHECK(act.red.hits == 1); // mutations land on Actions member Reducer
        ctx.reset(0);
        auto v = VcCatG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 11);
        CHECK(act.red.hits == 2); // persistent state across separate reductions
    }
    {
        std::string src = "2,3";
        DiagCtx ctx{src};
        ByValConstSelActions act;
        auto v = VcCatG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 42); // prvalue temporary Reducer with const noexcept operator()
    }
    {
        std::string src = "2,3";
        DiagCtx ctx{src};
        RvArgSelActions act;
        auto v = VcCatG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 23); // long long&& first arg, const long long& second arg
    }
}

// 5. Root anchor/seed no longer short-circuits reachable graph verification.
struct ShortCircG : peg::grammar<ShortCircG>
{
    RULE(num) { return +tok(digit); };
    RULE(bad_child) { return num >> ch(',') >> num; };
    RULE(root_anchor, long long) { return bad_child; };
    RULE(seeded_root) { return bad_child; };
    PEG_START(root_anchor);
};

struct BadChildSeedActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>&) { return 1; }
    };
    struct BadChildReducer
    {
        using result_type = long long;
        int operator()(peg::Span, long long a, long long b) { return static_cast<int>(a + b); }
    };
    struct SeededRootReducer
    {
        long long operator()(peg::Span, long long n) { return n; }
    };

    NumReducer reducer(ShortCircG::num_tag) { return {}; }
    BadChildReducer reducer(ShortCircG::bad_child_tag) { return {}; }
    SeededRootReducer reducer(ShortCircG::seeded_root_tag) { return {}; }
};

struct GoodChildActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct GoodChildReducer
    {
        long long operator()(peg::Span, long long a, long long b) { return a + b; }
    };
    struct SeededRootReducer
    {
        long long operator()(peg::Span, long long n) { return n; }
    };

    NumReducer reducer(ShortCircG::num_tag) { return {}; }
    GoodChildReducer reducer(ShortCircG::bad_child_tag) { return {}; }
    SeededRootReducer reducer(ShortCircG::seeded_root_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<ShortCircG, ShortCircG::bad_child_tag, GoodChildActions, DiagCtx>);
static_assert(
    !peg::TypedRuleFor<ShortCircG, ShortCircG::bad_child_tag, BadChildSeedActions, DiagCtx>);
static_assert(
    !peg::TypedRuleFor<ShortCircG, ShortCircG::root_anchor_tag, BadChildSeedActions, DiagCtx>);
static_assert(
    !peg::TypedRuleFor<ShortCircG, ShortCircG::seeded_root_tag, BadChildSeedActions, DiagCtx>);
static_assert(
    peg::TypedRuleFor<ShortCircG, ShortCircG::root_anchor_tag, GoodChildActions, DiagCtx>);
static_assert(
    peg::TypedRuleFor<ShortCircG, ShortCircG::seeded_root_tag, GoodChildActions, DiagCtx>);

static_assert(
    !peg::TypedRuleFor<ShortCircG, ShortCircG::root_anchor_tag, BadChildSeedActions, DiagCtx>);
static_assert(
    peg::TypedRuleFor<ShortCircG, ShortCircG::root_anchor_tag, GoodChildActions, DiagCtx>);

TEST_CASE("recognition R2: bad reachable seeded child rejected cleanly even for anchored root")
{
    std::string src = "1,2";
    DiagCtx ctx{src};
    GoodChildActions good;
    auto v = ShortCircG::parse(ShortCircG::root_anchor, ctx, good);
    REQUIRE(v.has_value());
    CHECK(*v == 3);
}

// 6. Template / overload Reducers late deduction; result_type + auto operator().
struct LateG : peg::grammar<LateG>
{
    RULE(base) { return +tok(digit); };
    RULE(add) { return base >> ch('+') >> base; };
    PEG_START(add);
};

struct GenLambdaLateActions
{
    struct BaseReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };

    BaseReducer reducer(LateG::base_tag) { return {}; }
    auto reducer(LateG::add_tag)
    {
        return [](peg::Span, auto a, auto b) -> long long {
            return a + b;
        };
    }
};

struct AutoWithResultTypeReducer
{
    using result_type = long long;
    template<class A, class B>
    auto operator()(peg::Span, A a, B b) const
    {
        return a + b;
    }
};

struct AutoWithSeedActions
{
    GenLambdaLateActions::BaseReducer reducer(LateG::base_tag) { return {}; }
    AutoWithResultTypeReducer reducer(LateG::add_tag) { return {}; }
};

static_assert(
    std::is_same_v<decltype(peg::detail::reducer_seed_box<GenLambdaLateActions, LateG::add_tag>()),
                   peg::detail::no_value>);
static_assert(
    std::is_same_v<decltype(peg::detail::reducer_seed_box<AutoWithSeedActions, LateG::add_tag>()),
                   peg::detail::box<long long>>);
static_assert(peg::TypedRuleFor<LateG, LateG::add_tag, GenLambdaLateActions, DiagCtx>);
static_assert(peg::TypedRuleFor<LateG, LateG::add_tag, AutoWithSeedActions, DiagCtx>);

TEST_CASE("recognition R2: generic lambda late relaxation and result_type with auto operator()")
{
    std::string src = "20+22";
    DiagCtx ctx{src};
    GenLambdaLateActions gen;
    auto v1 = LateG::parse(ctx, gen);
    REQUIRE(v1.has_value());
    CHECK(*v1 == 42);

    ctx.reset(0);
    AutoWithSeedActions auto_seed;
    auto v2 = LateG::parse(ctx, auto_seed);
    REQUIRE(v2.has_value());
    CHECK(*v2 == 42);
}

// 7. Runtime selector execution order, frequency and side effects.
struct SelOrderG : peg::grammar<SelOrderG>
{
    RULE(leaf_n) { return +tok(digit); };
    RULE(trans) { return leaf_n; };
    RULE(top) { return leaf_n >> ch(',') >> trans; };
    PEG_START(top);
};

struct SelOrderActions
{
    struct LeafReducer
    {
        std::vector<char>* events;
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            events->push_back('l'); // operator() runs after selector
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct TopReducer
    {
        std::vector<char>* events;
        long long operator()(peg::Span, long long a, long long b)
        {
            events->push_back('t');
            return a + b;
        }
    };

    std::vector<char> selector_events;
    int trans_selector_calls = 0;

    LeafReducer reducer(SelOrderG::leaf_n_tag)
    {
        selector_events.push_back('L');
        return LeafReducer{&selector_events};
    }
    peg::ResultOnlyReducer<long long> reducer(SelOrderG::trans_tag)
    {
        ++trans_selector_calls;
        return {};
    }
    TopReducer reducer(SelOrderG::top_tag)
    {
        selector_events.push_back('T');
        return TopReducer{&selector_events};
    }
};

static_assert(peg::TypedRuleFor<SelOrderG, SelOrderG::top_tag, SelOrderActions, DiagCtx>);

TEST_CASE("recognition R2: selector executes once per invoked Reducer branch in post-order")
{
    std::string src = "2,3";
    DiagCtx ctx{src};
    SelOrderActions act;
    (void)peg::rule_semantic_value_t<SelOrderG, SelOrderG::top_tag, SelOrderActions, DiagCtx>{};
    CHECK(act.selector_events.empty()); // static queries never execute selector

    auto v = SelOrderG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 5);
    // Two leaf_n reductions (selectors L, l, then L, l), transparent trans runs
    // no selector and no Reducer, then top terminal runs selector T then t.
    CHECK(act.selector_events == std::vector<char>{'L', 'l', 'L', 'l', 'T', 't'});
    CHECK(act.trans_selector_calls == 0);

    ctx.reset(0);
    auto p = SelOrderG::parse(ctx);
    REQUIRE(static_cast<bool>(p));
    act.selector_events.clear();
    CHECK(p.reduce(act) == 5);
    CHECK(
        act.selector_events ==
        std::vector<char>{'L', 'l', 'L', 'l', 'T', 't'}); // selector runs per reduction, not cached
    CHECK(act.trans_selector_calls == 0);
}

struct EmptyAnchorActions
{};

struct AnchorVerifyG : peg::grammar<AnchorVerifyG>
{
    RULE(num) { return +tok(digit); };
    RULE(bad_anchor, int) { return +tok(digit); };
    RULE(noncast_call, int) { return tok(digit); };
    RULE(multibranch, long long) { return num | tok(ch('x')); };
    RULE(zero_anchor, long long) { return eps; };
};

struct NoDefaultVal
{
    int v;
    NoDefaultVal() = delete;
    explicit NoDefaultVal(int x) : v{x} {}
    NoDefaultVal(NoDefaultVal&&) noexcept = default;
    NoDefaultVal& operator=(NoDefaultVal&&) noexcept = default;
};

struct AnchorZeroG : peg::grammar<AnchorZeroG>
{
    RULE(anch_z, NoDefaultVal) { return eps; };
    RULE(seeded_z) { return eps; };
};

struct SeedOnlyNoDefault
{
    peg::ResultOnlyReducer<NoDefaultVal> reducer(AnchorZeroG::seeded_z_tag) { return {}; }
};

struct AnchorBadActions
{
    struct BadCall
    {
        std::string operator()(peg::Span, char) { return "x"; }
    };
    BadCall reducer(AnchorVerifyG::noncast_call_tag) { return {}; }
};

struct MultiBranchAnchorActions
{
    struct TopR
    {
        int operator()(peg::Span, long long n) const { return static_cast<int>(n); }
        long long operator()(peg::Span, char c) const { return static_cast<long long>(c); }
    };
    struct NumR
    {
        long long operator()(peg::Span, const std::vector<char>& d) const
        {
            return d.empty() ? 0LL : static_cast<long long>(d[0] - '0');
        }
    };
    TopR reducer(AnchorVerifyG::multibranch_tag) { return {}; }
    NumR reducer(AnchorVerifyG::num_tag) { return {}; }
};

struct VoidCallG : peg::grammar<VoidCallG>
{
    RULE(vr) { return +tok(digit); };
    PEG_START(vr);
};

struct VoidCallActions
{
    int* calls;
    struct VoidR
    {
        using result_type = void;
        int* calls;
        void operator()(peg::Span, const std::vector<char>&) const { ++(*calls); }
    };
    VoidR reducer(VoidCallG::vr_tag) { return {calls}; }
};

static_assert(!peg::TypedRuleFor<AnchorVerifyG,
                                 AnchorVerifyG::bad_anchor_tag,
                                 EmptyAnchorActions,
                                 peg::Context<char>>);
static_assert(!peg::TypedRuleFor<AnchorVerifyG,
                                 AnchorVerifyG::noncast_call_tag,
                                 AnchorBadActions,
                                 peg::Context<char>>);
static_assert(peg::TypedRuleFor<AnchorVerifyG,
                                AnchorVerifyG::multibranch_tag,
                                MultiBranchAnchorActions,
                                peg::Context<char>>);
static_assert(peg::TypedRuleFor<AnchorVerifyG,
                                AnchorVerifyG::zero_anchor_tag,
                                EmptyAnchorActions,
                                peg::Context<char>>);
static_assert(
    !peg::
        TypedRuleFor<AnchorZeroG, AnchorZeroG::anch_z_tag, EmptyAnchorActions, peg::Context<char>>);
static_assert(!peg::TypedRuleFor<AnchorZeroG,
                                 AnchorZeroG::seeded_z_tag,
                                 SeedOnlyNoDefault,
                                 peg::Context<char>>);
static_assert(peg::TypedRuleFor<VoidCallG, VoidCallG::vr_tag, VoidCallActions, peg::Context<char>>);

TEST_CASE("typed reduction: anchor and transparent branches verify runtime cast validity")
{
    {
        std::string in = "3";
        peg::Context ctx{in};
        MultiBranchAnchorActions act;
        auto v = AnchorVerifyG::parse(AnchorVerifyG::multibranch, ctx, act);
        REQUIRE(v.has_value());
        static_assert(std::is_same_v<std::remove_cvref_t<decltype(*v)>, long long>);
        CHECK(*v == 3LL);
        ctx.reset(0);
        auto p = AnchorVerifyG::parse(AnchorVerifyG::multibranch, ctx);
        REQUIRE(static_cast<bool>(p));
        CHECK(p.reduce(act) == 3LL);
    }
    {
        std::string in = "x";
        peg::Context ctx{in};
        MultiBranchAnchorActions act;
        auto v = AnchorVerifyG::parse(AnchorVerifyG::multibranch, ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == static_cast<long long>('x'));
    }
    {
        std::string in = "unused";
        peg::Context ctx{in};
        EmptyAnchorActions act;
        auto z = AnchorVerifyG::parse(AnchorVerifyG::zero_anchor, ctx, act);
        REQUIRE(z.has_value());
        CHECK(*z == 0LL);
    }
    {
        std::string in = "7";
        peg::Context ctx{in};
        int calls = 0;
        VoidCallActions act{&calls};
        auto r = VoidCallG::parse(ctx, act);
        CHECK(r);
        CHECK(calls == 1);
        ctx.reset(0);
        auto p = VoidCallG::parse(ctx);
        REQUIRE(static_cast<bool>(p));
        p.reduce(act);
        CHECK(calls == 2);
    }
}

struct VoidDiscardG : peg::grammar<VoidDiscardG>
{
    RULE(num) { return +tok(digit); };
    RULE(v_call) { return +tok(digit); };
    RULE(v_trans) { return num; };
    RULE(v_bad_mode) { return num >> ch(',') >> num; };
    PEG_START(v_call);
};

struct VoidDiscardActions
{
    int* calls;
    struct NumR
    {
        long long operator()(peg::Span, const std::vector<char>& d) const
        {
            return d.empty() ? 0LL : static_cast<long long>(d[0] - '0');
        }
    };
    struct SeedCall
    {
        using result_type = void;
        int* calls;
        int operator()(peg::Span, const std::vector<char>&) const
        {
            ++(*calls);
            return 42;
        }
    };
    struct BadModeCall
    {
        using result_type = void;
        int operator()(peg::Span, char) const { return 1; }
    };
    NumR reducer(VoidDiscardG::num_tag) { return {}; }
    SeedCall reducer(VoidDiscardG::v_call_tag) { return {calls}; }
    peg::ResultOnlyReducer<void> reducer(VoidDiscardG::v_trans_tag) { return {}; }
    BadModeCall reducer(VoidDiscardG::v_bad_mode_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<VoidDiscardG,
                                VoidDiscardG::v_call_tag,
                                VoidDiscardActions,
                                peg::Context<char>>);
static_assert(peg::TypedRuleFor<VoidDiscardG,
                                VoidDiscardG::v_trans_tag,
                                VoidDiscardActions,
                                peg::Context<char>>);
static_assert(!peg::TypedRuleFor<VoidDiscardG,
                                 VoidDiscardG::v_bad_mode_tag,
                                 VoidDiscardActions,
                                 peg::Context<char>>);

TEST_CASE("typed reduction: void seed discards non-void Reducer return and transparent arg")
{
    std::string in = "12";
    peg::Context ctx{in};
    int calls = 0;
    VoidDiscardActions act{&calls};

    bool ok = VoidDiscardG::parse(ctx, act);
    CHECK(ok);
    CHECK(calls == 1);

    ctx.reset(0);
    auto p = VoidDiscardG::parse(ctx);
    REQUIRE(static_cast<bool>(p));
    static_assert(std::is_void_v<decltype(p.reduce(act))>);
    p.reduce(act);
    CHECK(calls == 2);

    ctx.reset(0);
    bool ok_trans = VoidDiscardG::parse(VoidDiscardG::v_trans, ctx, act);
    CHECK(ok_trans);
    CHECK(calls == 2);
}

} // namespace
