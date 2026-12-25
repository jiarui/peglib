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

struct CalcR2 : peg::recognition_grammar<CalcR2>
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
    long long reduce(CalcR2::number_tag, peg::Span, const std::vector<char>& digits)
    {
        long long n = 0;
        for (char c : digits) {
            n = n * 10 + (c - '0');
        }
        return n;
    }

    long long
    reduce(CalcR2::term_tag, peg::Span, long long first, const std::vector<long long>& rest)
    {
        long long acc = first;
        for (long long v : rest) {
            acc *= v;
        }
        return acc;
    }

    long long reduce(CalcR2::expr_tag,
                     peg::Span,
                     long long first,
                     const std::vector<std::tuple<char, long long>>& rest)
    {
        long long acc = first;
        for (const auto& item : rest) {
            const char op = std::get<0>(item);
            const long long rhs = std::get<1>(item);
            acc = op == '+' ? acc + rhs : acc - rhs;
        }
        return acc;
    }

    long long reduce(CalcR2::list_tag, peg::Span, std::vector<long long> values)
    {
        long long sum = 0;
        for (long long v : values) {
            sum += v;
        }
        return sum;
    }
};

struct IrTyped
{
    std::string reduce(CalcR2::number_tag, peg::Span, const std::vector<char>& digits)
    {
        return "N(" + std::string(digits.begin(), digits.end()) + ")";
    }
    std::string reduce(CalcR2::factor_tag, peg::Span, std::string v) { return v; }
    std::string
    reduce(CalcR2::term_tag, peg::Span, std::string first, const std::vector<std::string>& rest)
    {
        std::string out = first;
        for (const auto& s : rest) {
            out += "*" + s;
        }
        return out;
    }
    std::string reduce(CalcR2::expr_tag,
                       peg::Span,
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

static_assert(!peg::FixedValueActions<CalcTyped>);
static_assert(peg::TypedRuleFor<CalcR2, CalcR2::expr_tag, CalcTyped, DiagCtx>);
static_assert(peg::TypedRuleFor<CalcR2, CalcR2::factor_tag, CalcTyped, DiagCtx>);
static_assert(
    std::is_same_v<peg::rule_semantic_value_t<CalcR2, CalcR2::factor_tag, CalcTyped, DiagCtx>,
                   long long>);

// Both signatures present: normal positional signature must win.
struct BothSepActions
{
    long long reduce(CalcR2::number_tag, peg::Span, const std::vector<char>& d)
    {
        return CalcTyped{}.reduce(CalcR2::number_tag{}, peg::Span{}, d);
    }
    long long
    reduce(CalcR2::sep_pair_tag, peg::Span, long long first, const std::vector<long long>& rest)
    {
        (void)rest;
        return first * 1000;
    }
    long long reduce(CalcR2::sep_pair_tag, peg::Span, std::vector<long long> all)
    {
        return static_cast<long long>(all.size());
    }
};

// Only the 1-vector overload: separated-list fallback seeds and verifies.
struct SepOnlyActions
{
    long long reduce(CalcR2::number_tag, peg::Span, const std::vector<char>& d)
    {
        return CalcTyped{}.reduce(CalcR2::number_tag{}, peg::Span{}, d);
    }
    long long reduce(CalcR2::sep_pair_tag, peg::Span, const std::vector<long long>& all)
    {
        long long sum = 0;
        for (long long v : all) {
            sum += v;
        }
        return sum + 77;
    }
};

static_assert(peg::TypedRuleFor<CalcR2, CalcR2::sep_pair_tag, SepOnlyActions, DiagCtx>);
static_assert(!peg::TypedRuleFor<CalcR2, CalcR2::sep_pair_tag, CalcTyped, DiagCtx>);

// Legacy differential oracle over the same shape without left recursion.
struct LegacyCalcR2 : ::peg::grammar<LegacyCalcR2, long long>
{
    RULE(number, long long) { return +tok(digit); };
    ACT(number) = [](peg::Span, const std::vector<char>& digits) -> long long {
        long long n = 0;
        for (char c : digits) {
            n = n * 10 + (c - '0');
        }
        return n;
    };
    RULE(factor, long long) { return number | (ch('(') >> expr >> ch(')')); };
    ACT(factor) = [](peg::Span, long long v) -> long long {
        return v;
    };
    RULE(term, long long) { return factor >> *(ch('*') >> factor); };
    ACT(term) = [](peg::Span, long long first, std::vector<long long> rest) -> long long {
        long long acc = first;
        for (long long v : rest) {
            acc *= v;
        }
        return acc;
    };
    RULE(expr, long long) { return term >> *((tok(ch('+')) | tok(ch('-'))) >> term); };
    ACT(expr) =
        [](peg::Span, long long first, std::vector<std::tuple<char, long long>> rest) -> long long {
        long long acc = first;
        for (const auto& item : rest) {
            acc = std::get<0>(item) == '+' ? acc + std::get<1>(item) : acc - std::get<1>(item);
        }
        return acc;
    };
};

// ---------------------------------------------------------------------------
// Typed value differential against legacy parse_ast.
// ---------------------------------------------------------------------------

TEST_CASE("recognition R2: typed reduction matches legacy parse_ast differential")
{
    CalcTyped actions;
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

            std::optional<long long> legacy;
            std::optional<long long> shortcut;
            bool parsed_flag = false;
            long long from_table = -1;
            std::size_t lpos = start;
            std::size_t rpos = start;

            if (which == 0) {
                legacy = LegacyCalcR2::parse_ast(LegacyCalcR2::expr, lctx);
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
                legacy = LegacyCalcR2::parse_ast(LegacyCalcR2::term, lctx);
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
                legacy = LegacyCalcR2::parse_ast(LegacyCalcR2::factor, lctx);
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

            CHECK(shortcut.has_value() == legacy.has_value());
            if (legacy && shortcut) {
                CHECK(*shortcut == *legacy);
                CHECK(from_table == *legacy);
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
            int* calls;
            long long reduce(CalcR2::number_tag, peg::Span, const std::vector<char>&)
            {
                ++*calls;
                return 0;
            }
            long long reduce(CalcR2::list_tag, peg::Span, std::vector<long long>)
            {
                ++*calls;
                return 0;
            }
        } counting{&called};
        auto v = CalcR2::parse(CalcR2::list, ctx, counting);
        CHECK_FALSE(v.has_value());
        CHECK(called == 0); // recognition failed: no Actions run at all
        (void)actions;
    }
}

// ---------------------------------------------------------------------------
// Shapes: tuple child, nested seq wrapper, anchors, lexeme, void rules, leaves.
// ---------------------------------------------------------------------------

struct ShapeG : peg::recognition_grammar<ShapeG>
{
    RULE(num) { return +tok(digit); };
    RULE(pair_r, std::tuple<long long, long long>) { return num >> ch(',') >> num; };
    RULE(use_tuple) { return pair_r >> tok_lit("..") >> -(num); };
    RULE(nested_wrap) { return commit(num >> ch(',') >> num) >> tok(';'); };
    RULE(anchor_long, long long) { return num; };
    RULE(anchor_parent) { return anchor_long >> ch(',') >> num; };
    RULE(lex_wrap) { return lexeme(num >> ch(',') >> num); };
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
    long long reduce(ShapeG::num_tag, peg::Span, const std::vector<char>& d)
    {
        long long n = 0;
        for (char c : d) {
            n = n * 10 + (c - '0');
        }
        return n;
    }
    std::tuple<long long, long long> reduce(ShapeG::pair_r_tag, peg::Span, long long a, long long b)
    {
        return {a, b};
    }
    long long reduce(ShapeG::use_tuple_tag,
                     peg::Span,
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
    long long
    reduce(ShapeG::nested_wrap_tag, peg::Span, std::tuple<long long, long long> pair_v, char sep)
    {
        return std::get<0>(pair_v) * 100 + std::get<1>(pair_v) * 10 + (sep == ';' ? 3 : 0);
    }
    // Anchor RULE(anchor_long, long long) converts int reduce result to long long.
    int reduce(ShapeG::anchor_long_tag, peg::Span, long long n) { return static_cast<int>(n + 1); }
    long long reduce(ShapeG::anchor_parent_tag, peg::Span, long long a, long long b)
    {
        return a * 1000 + b;
    }
    long long reduce(ShapeG::lex_wrap_tag, peg::Span, long long a, long long b)
    {
        return a * 10 + b;
    }
    long long reduce(ShapeG::match_leaf_tag, peg::Span, peg::Span leaf_sp)
    {
        return static_cast<long long>(leaf_sp.end - leaf_sp.start) * 7;
    }
};

static_assert(peg::TypedRuleFor<ShapeG, ShapeG::use_tuple_tag, ShapeActions, DiagCtx>);

TEST_CASE("recognition R2: typed leaf, tuple child, anchor and lexeme shapes")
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

struct TokG : peg::recognition_grammar<TokG>
{
    static constexpr auto t_is(int id) { return peg::tok_is<TokenElem, int>{id}; }
    RULE(one) { return tok(t_is(7)) >> t_is(8); };
    PEG_START(one);
};

struct TokTyped
{
    TokenElem reduce(TokG::one_tag, peg::Span, TokenElem got, peg::Span rule_sp)
    {
        (void)rule_sp;
        return got;
    }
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
struct VoidG : peg::recognition_grammar<VoidG>
{
    RULE(side) { return lit("go"); };
    RULE(num) { return +tok(digit); };
    RULE(both) { return side >> num >> side; };
    PEG_START(both);
};

struct VoidActions
{
    std::vector<int>* log;
    void reduce(VoidG::side_tag, peg::Span sp) { log->push_back(static_cast<int>(sp.start)); }
    long long reduce(VoidG::num_tag, peg::Span, const std::vector<char>& d)
    {
        long long n = 0;
        for (char c : d) {
            n = n * 10 + (c - '0');
        }
        return n;
    }
    long long reduce(VoidG::both_tag, peg::Span, long long n)
    {
        log->push_back(1000 + static_cast<int>(n));
        return n * 2;
    }
};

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

struct NdG : peg::recognition_grammar<NdG>
{
    RULE(one) { return +tok(digit); };
    PEG_START(one);
};

struct NdActions
{
    NoDef reduce(NdG::one_tag, peg::Span, const std::vector<char>& d)
    {
        return NoDef{static_cast<int>(d.size())};
    }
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

struct SealG : peg::recognition_grammar<SealG>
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
    int* zero_calls;
    long long reduce(SealG::sub_tag, peg::Span, char c) { return c - '0'; }
    long long reduce(SealG::junk_tag, peg::Span, char a, char b)
    {
        (void)a;
        (void)b;
        return 0;
    }
    long long reduce(SealG::bad_tag, peg::Span) { return 0; }
    long long reduce(SealG::zero_tag, peg::Span)
    {
        ++*zero_calls;
        return 9;
    }
    long long
    reduce(SealG::root_tag, peg::Span, long long a, long long b, long long z1, long long z2)
    {
        // Root body is alternation: winner branch has 4 non-void rule_ref children.
        return a * 1000 + b * 100 + z1 * 10 + z2;
    }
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
    const bool root_skip_before = work.view(root_before).skipped();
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
        CHECK(!has_flag(ev.flags(), EntryFlags::memo_linked));
        CHECK(!has_flag(ev.flags(), EntryFlags::memo_pinned));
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
    CHECK(sealed_root.skipped() == root_skip_before);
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

struct MemoActG : peg::recognition_grammar<MemoActG>
{
    RULE(dig) { return tok(digit); };
    RULE(top) { return &(dig >> dig) >> dig >> dig; };
    PEG_START(top);
};

struct CountDigActions
{
    int* calls;
    long long reduce(MemoActG::dig_tag, peg::Span sp, char c)
    {
        ++*calls;
        return static_cast<long long>((sp.start + 1) * 100 + (c - '0'));
    }
    long long reduce(MemoActG::top_tag, peg::Span, long long a, long long b)
    {
        return a * 10000 + b;
    }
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

struct TrackG : peg::recognition_grammar<TrackG>
{
    RULE(leafv) { return +tok(digit); };
    RULE(add) { return leafv >> ch(',') >> leafv; };
    RULE(sum) { return add >> ch(';') >> add; };
    PEG_START(sum);
};

struct TrackGood
{
    TBox reduce(TrackG::leafv_tag, peg::Span, const std::vector<char>&) { return TBox{1}; }
    TBox reduce(TrackG::add_tag, peg::Span, TBox a, TBox b)
    {
        (void)b;
        return a;
    }
    TBox reduce(TrackG::sum_tag, peg::Span, TBox a, TBox b)
    {
        (void)b;
        return a;
    }
};

struct TrackThrowAtSum
{
    bool* enable;
    TBox reduce(TrackG::leafv_tag, peg::Span, const std::vector<char>&) { return TBox{1}; }
    TBox reduce(TrackG::add_tag, peg::Span, TBox a, TBox b)
    {
        (void)b;
        return a;
    }
    TBox reduce(TrackG::sum_tag, peg::Span, TBox a, TBox b)
    {
        (void)b;
        if (*enable) {
            throw BoomError{"sum-action-boom"};
        }
        return a;
    }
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

struct LegacyNumActions
{
    long long reduce(LegacyCalcR2::number_tag, peg::Span, const std::vector<char>& d)
    {
        long long n = 0;
        for (char c : d) {
            n = n * 10 + (c - '0');
        }
        return n;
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

// Actions result_type<Tag> hint priority and interaction with RULE(name, T) anchors.
struct HintGrammar : peg::recognition_grammar<HintGrammar>
{
    RULE(num) { return +tok(digit); };
    RULE(anchored, int) { return num; };
    RULE(unanchored) { return num >> ch('+') >> num; };
    RULE(cyc_a) { return cyc_b >> ch('x'); };
    RULE(cyc_b) { return cyc_a; };
    PEG_START(unanchored);
};

struct HintActions
{
    // Hint says long long for all tags; RULE(anchored, int) anchor must win over hint.
    template<class Tag>
    using result_type = long long;

    long long reduce(HintGrammar::num_tag, peg::Span, const std::vector<char>& d)
    {
        long long n = 0;
        for (char c : d) {
            n = n * 10 + (c - '0');
        }
        return n;
    }
    // Note: rule cyc_a and cyc_b form a pure type cycle without branches calling reduce;
    // hint still supplies their lookup type for parents, and their own reduce
    // branches are resolved at reduction instantiation.
    long long reduce(HintGrammar::unanchored_tag, peg::Span, long long a, long long b)
    {
        return a + b;
    }
};

static_assert(peg::TypedRuleFor<HintGrammar, HintGrammar::unanchored_tag, HintActions, DiagCtx>);
static_assert(
    std::is_same_v<
        peg::rule_semantic_value_t<HintGrammar, HintGrammar::anchored_tag, HintActions, DiagCtx>,
        int>);
static_assert(
    std::is_same_v<
        peg::rule_semantic_value_t<HintGrammar, HintGrammar::unanchored_tag, HintActions, DiagCtx>,
        long long>);

TEST_CASE("recognition R2: Actions result_type hint priority and anchor precedence")
{
    std::string src = "3+4";
    DiagCtx ctx{src};
    HintActions act;
    auto v = HintGrammar::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 7); // unanchored branch args resolve num via hint long long -> 3 + 4

    ctx.reset(0);
    auto p = HintGrammar::parse(HintGrammar::unanchored, ctx);
    REQUIRE(static_cast<bool>(p));
    CHECK(p.reduce(act) == 7);
}

TEST_CASE("recognition R2: free parse_recognition works on legacy PEG_GRAMMAR types")
{
    std::string src = "27+1";
    DiagCtx ctx{src};
    LegacyNumActions act;

    static_assert(std::is_same_v<
                  decltype(peg::parse_recognition<LegacyCalcR2, LegacyCalcR2::number_tag>(ctx)),
                  peg::ParseResult<LegacyCalcR2, LegacyCalcR2::number_tag, DiagCtx>>);
    auto p = peg::parse_recognition<LegacyCalcR2, LegacyCalcR2::number_tag>(ctx);
    REQUIRE(static_cast<bool>(p));
    CHECK(p.reduce(act) == 27);
    CHECK(ctx.mark() == 2u);

    ctx.reset(0);
    auto opt = peg::parse_recognition<LegacyCalcR2, LegacyCalcR2::number_tag>(ctx, act);
    REQUIRE(opt.has_value());
    CHECK(*opt == 27);
    CHECK(ctx.mark() == 2u);
}

} // namespace
