// R3 left-recursion protocol tests on RecognitionTable: direct/indirect/mutual/
// factored LR, longest match and fixed point, cut/commit/Abort, Actions only on
// the accepted path, long chains, exception cleanup and reuse across all three
// Diag policies, unique live memo version, old-version child links, survivor
// re-stamping, Build/Drop and sealed DAG invariants, and paged FileSource LR.
#include "doctest.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <peglib.h>
#include <peglib/file.h>

namespace
{

using peg::BodyItemKind;
using peg::EntryFlags;
using peg::EntryRef;
using peg::EntryView;
using peg::MatchStatus;
using peg::RuleId;

struct LrSub : peg::grammar<LrSub>
{
    RULE(number) { return +tok(digit); };
    RULE(sub_more) { return sub >> ch('-') >> number; };
    RULE(sub) { return sub_more | number; };
    RULE(start) { return sub >> eof; };
    PEG_START(start);
};

struct SubActions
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

    struct SubReducer
    {
        using result_type = long long;
        long long operator()(peg::Span, long long a, long long b) const { return a - b; }
    };

    NumReducer reducer(LrSub::number_tag) { return {}; }
    SubReducer reducer(LrSub::sub_more_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<LrSub, LrSub::sub_tag, SubActions, peg::Context<char>>);

struct PEG_GRAMMAR(LrIndirect)
{
    RULE(number) { return tok(digit); };
    RULE(more) { return root >> ch('+') >> number; };
    RULE(root) { return more | number; };
    RULE(quiet) { return !root >> tok(alpha); };
    RULE(top) { return root >> eof; };
    PEG_START(top);
};

struct LrIndirectActions
{
    struct Num
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct More
    {
        using result_type = int;
        int operator()(peg::Span, int a, int b) const { return a + b; }
    };
    Num reducer(LrIndirect::number_tag) { return {}; }
    More reducer(LrIndirect::more_tag) { return {}; }
};

struct PEG_GRAMMAR(LrMutual)
{
    RULE(x) { return tok('x'); };
    RULE(m) { return l >> ch('m'); };
    RULE(l) { return m | x; };
    RULE(top) { return l >> eof; };
    PEG_START(top);
};

struct LrMutualActions
{
    struct X
    {
        using result_type = int;
        int operator()(peg::Span, char) const { return 0; }
    };
    struct M
    {
        using result_type = int;
        int operator()(peg::Span, int left) const { return left + 1; }
    };
    X reducer(LrMutual::x_tag) { return {}; }
    M reducer(LrMutual::m_tag) { return {}; }
};

// Ported factored indirect LR cycle from capture_test.cpp.
struct PEG_GRAMMAR(LrFactored)
{
    RULE(Name)
    {
        return pred([](char c) { return c >= 'a' && c <= 'z'; });
    };
    RULE(var_name) { return Name; };
    RULE(var_field) { return prefixexp >> ch('.') >> Name; };
    RULE(var) { return var_field | var_name; };
    RULE(prefixexp) { return var; };
    RULE(exp) { return prefixexp; };
    RULE(chunk) { return exp >> eof; };
    PEG_START(chunk);
};

struct LrFactoredActions
{
    struct NameR
    {
        using result_type = int;
        int operator()(peg::Span) const { return 1; }
    };
    struct NamePass
    {
        int operator()(peg::Span, int v) const { return v; }
    };
    struct FieldR
    {
        using result_type = int;
        int operator()(peg::Span, int a, int b) const { return a + b; }
    };
    NameR reducer(LrFactored::Name_tag) { return {}; }
    NamePass reducer(LrFactored::var_name_tag) { return {}; }
    FieldR reducer(LrFactored::var_field_tag) { return {}; }
};

struct PEG_GRAMMAR(LrFixedPoint)
{
    RULE(root, peg::Span) { return (root >> ch('+')) | tok_lit("n"); };
    RULE(fixed, peg::Span) { return (fixed >> eps) | tok_lit("n"); };
    RULE(empty)
    {
        return matcher([](auto&, peg::Span sp) -> std::optional<peg::Span> { return sp; });
    };
    RULE(empty_root, peg::Span) { return (empty_root >> eps) | empty; };
    PEG_START(root);
};

struct EmptyActions
{};

struct PEG_GRAMMAR(LrCut)
{
    RULE(n) { return tok(digit); };
    RULE(tail) { return e >> ch('+') >> commit(cut >> n); };
    RULE(e) { return tail | n; };
    RULE(root) { return e >> eof; };
    PEG_START(root);
};

struct LrCutActions
{
    struct N
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct Tail
    {
        using result_type = int;
        int operator()(peg::Span, int a, int b) const { return a + b; }
    };
    N reducer(LrCut::n_tag) { return {}; }
    Tail reducer(LrCut::tail_tag) { return {}; }
};

struct PEG_GRAMMAR(LrOrder)
{
    RULE(number) { return tok(digit); };
    RULE(more) { return root >> ch('+') >> number; };
    RULE(root) { return more | number; };
    RULE(top) { return root >> eof; };
    PEG_START(top);
};

struct OrderActions
{
    std::vector<std::string>* events = nullptr;

    struct N
    {
        using result_type = int;
        std::vector<std::string>* ev;
        int operator()(peg::Span, char c) const
        {
            ev->push_back("n");
            return c - '0';
        }
    };
    struct M
    {
        using result_type = int;
        std::vector<std::string>* ev;
        int operator()(peg::Span, int a, int b) const
        {
            ev->push_back("m");
            return a + b;
        }
    };
    struct R
    {
        using result_type = int;
        std::vector<std::string>* ev;
        int operator()(peg::Span, int v) const
        {
            ev->push_back("r");
            return v;
        }
    };
    struct T
    {
        using result_type = int;
        std::vector<std::string>* ev;
        int operator()(peg::Span, int v) const
        {
            ev->push_back("t");
            return v;
        }
    };

    N reducer(LrOrder::number_tag) { return {events}; }
    M reducer(LrOrder::more_tag) { return {events}; }
    R reducer(LrOrder::root_tag) { return {events}; }
    T reducer(LrOrder::top_tag) { return {events}; }
};

struct FixedLongActions
{
    using value_type = long long;

    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp) const
    {
        const std::string text = actx.slice(sp);
        return text.empty() ? 0 : (text[0] - '0');
    }

    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> args) const
    {
        if (args.size() == 2) {
            return args[0] + args[1];
        }
        return args.empty() ? 0 : args[0];
    }
};

struct BombUser
{
    int calls = 0;
    int throw_on = 1;
};

struct PEG_GRAMMAR(LrThrow)
{
    RULE(base) { return ch('a'); };
    RULE(bomb)
    {
        return matcher([](auto& ctx, peg::Span sp) -> std::optional<peg::Span> {
            if (sp.start < ctx.input_size() && ctx.at(sp.start) == 'b') {
                ++ctx.user().calls;
                if (ctx.user().calls == ctx.user().throw_on) {
                    throw std::runtime_error{"lr-growth-boom"};
                }
                return peg::Span{sp.start, sp.start + 1};
            }
            return std::nullopt;
        });
    };
    RULE(tail) { return root >> ch('+') >> bomb; };
    RULE(root) { return tail | base; };
    PEG_START(root);
};

struct LrThrowActions
{
    struct B
    {
        using result_type = int;
        int operator()(peg::Span, peg::Span) const { return 1; }
    };
    struct Tail
    {
        using result_type = int;
        int operator()(peg::Span, int a, int) const { return a + 1; }
    };
    struct Base
    {
        using result_type = int;
        int operator()(peg::Span) const { return 0; }
    };
    B reducer(LrThrow::bomb_tag) { return {}; }
    Tail reducer(LrThrow::tail_tag) { return {}; }
    Base reducer(LrThrow::base_tag) { return {}; }
};

struct NestedHeadG : peg::grammar<NestedHeadG>
{
    RULE(base) { return lit("c"); };
    RULE(B) { return (B >> ch('b')) | (B >> ch('x')) | base; };
    RULE(A) { return (A >> ch('a')) | (B >> A) | base; };
    RULE(root) { return (A | B) >> eof; };
    PEG_START(root);
};

struct PEG_GRAMMAR(PagedLR)
{
    RULE(n) { return tok(digit); };
    RULE(e) { return e >> ch('+') >> n | n; };
    RULE(root) { return e >> commit(cut >> eof) | e; };
    PEG_START(root);
};

struct PagedActions
{
    struct Num
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct Sum
    {
        using result_type = int;
        int operator()(peg::Span, int a, int b) const { return a + b; }
    };
    Num reducer(PagedLR::n_tag) { return {}; }
    Sum reducer(PagedLR::e_tag) { return {}; }
};

void check_dag_no_cycle(const peg::RecognitionTable& t)
{
    std::vector<unsigned char> color(t.entry_count(), 0);
    for (std::size_t i = 0; i < t.entry_count(); ++i) {
        if (color[i] != 0) {
            continue;
        }
        std::vector<std::pair<std::size_t, bool>> stack;
        stack.emplace_back(i, false);
        while (!stack.empty()) {
            const auto [idx, exiting] = stack.back();
            stack.pop_back();
            if (exiting) {
                color[idx] = 2;
                continue;
            }
            REQUIRE(color[idx] != 1u);
            color[idx] = 1;
            stack.emplace_back(idx, true);
            std::vector<std::size_t> children;
            for (const auto& bi : t.view(EntryRef{idx}).body()) {
                if (bi.kind() == BodyItemKind::child) {
                    children.push_back(bi.child_ref().value());
                }
            }
            for (auto it = children.rbegin(); it != children.rend(); ++it) {
                if (color[*it] == 1) {
                    FAIL_CHECK("cycle detected in sealed RecognitionTable");
                }
                if (color[*it] == 0) {
                    stack.emplace_back(*it, false);
                }
            }
        }
    }
}

void check_cursors_consume_all(const peg::RecognitionTable& t)
{
    for (std::size_t i = 0; i < t.entry_count(); ++i) {
        const EntryView v = t.view(EntryRef{i});
        peg::EntryCursor cursor{v};
        std::size_t steps = 0;
        while (!cursor.at_end()) {
            const EntryView child = cursor.child();
            if (cursor.item().kind() == BodyItemKind::child) {
                REQUIRE(child.valid());
                REQUIRE(cursor.item().child_ref() == child.ref());
            }
            cursor.next();
            ++steps;
        }
        CHECK(steps == v.body().size());
        CHECK(cursor.index() == v.body().size());
    }
}

TEST_CASE("LR R3: direct left associativity, four parse entries, two recognize entries")
{
    const std::string input = "1-2-3";
    {
        std::string s = input;
        peg::Context<char> ctx{s};
        SubActions actions;
        auto value = LrSub::parse(ctx, actions);
        REQUIRE(value.has_value());
        CHECK(*value == -4);
        CHECK(ctx.ended());
    }
    {
        std::string s = input;
        peg::Context<char> ctx{s};
        auto parsed = LrSub::parse(ctx);
        REQUIRE(static_cast<bool>(parsed));
        CHECK(parsed.table().invariants_hold());
        CHECK(parsed.root().source_begin() == 0u);
        check_dag_no_cycle(parsed.table());
        check_cursors_consume_all(parsed.table());

        SubActions plain_actions;
        CHECK(parsed.reduce(plain_actions) == -4);

        struct StrActions
        {
            struct N
            {
                using result_type = std::string;
                std::string operator()(peg::Span, const std::vector<char>& d) const
                {
                    return std::string(d.begin(), d.end());
                }
            };
            struct S
            {
                using result_type = std::string;
                std::string operator()(peg::Span, std::string a, std::string b) const
                {
                    return "(" + a + "-" + b + ")";
                }
            };
            N reducer(LrSub::number_tag) { return {}; }
            S reducer(LrSub::sub_more_tag) { return {}; }
        } sa;
        CHECK(parsed.reduce(sa) == "((1-2)-3)");
        CHECK(ctx.ended());
    }
    {
        std::string s = input;
        peg::Context<char> ctx{s};
        peg::Context<char, void, peg::diag_single> sctx{s};
        CHECK(static_cast<bool>(LrSub::parse(LrSub::start, ctx)));
        SubActions sa;
        auto sv = LrSub::parse(LrSub::start, sctx, sa);
        REQUIRE(sv.has_value());
        CHECK(*sv == -4);
        CHECK(sctx.ended());
    }
    {
        const std::string bad = "1-2+3";
        std::string b1 = bad, b2 = bad, b3 = bad, b4 = bad;
        peg::Context<char> ctx1{b1};
        peg::Context<char> ctx2{b2};
        peg::Context<char, void, peg::diag_single> ctx3{b3};
        peg::Context<char, void, peg::diag_none> ctx4{b4};
        SubActions actions;
        CHECK_FALSE(LrSub::parse(ctx1, actions).has_value());
        CHECK(ctx1.mark() == 0u);
        auto failed = LrSub::parse(LrSub::start, ctx2);
        CHECK_FALSE(static_cast<bool>(failed));
        CHECK_THROWS_AS(failed.reduce(actions), std::logic_error);
        peg::ParseResult<LrSub, LrSub::start_tag, peg::Context<char>> default_failed;
        CHECK_THROWS_AS(default_failed.reduce(actions), std::logic_error);
        CHECK_FALSE(LrSub::recognize(ctx3));
        CHECK_FALSE(LrSub::recognize(LrSub::start, ctx4));
    }
}

TEST_CASE("LR R3: indirect, mutual, factored and predicate-quiet scenarios")
{
    LrIndirectActions ia;
    for (const auto& [text, expected] :
         {std::pair{"1", 1}, {"1+2", 3}, {"1+2+3", 6}, {"1+2+3+4", 10}}) {
        std::string s = text;
        peg::Context<char> ctx{s};
        auto v = LrIndirect::parse(ctx, ia);
        REQUIRE(v.has_value());
        CHECK(*v == expected);
        CHECK(ctx.ended());

        peg::Context<char> rctx{s};
        CHECK(LrIndirect::recognize(rctx));
        CHECK(rctx.ended());
    }
    {
        std::string q = "x";
        peg::Context<char> qctx{q};
        CHECK(static_cast<bool>(LrIndirect::parse(LrIndirect::quiet, qctx)));
        CHECK(qctx.ended());
        CHECK_FALSE(qctx.has_error());
        CHECK(!qctx.take_error().has_value());
    }

    LrFactoredActions fa;
    for (const auto& [text, expected] : {std::pair{"a", 1}, {"a.b", 2}, {"a.b.c", 3}}) {
        std::string s = text;
        peg::Context<char> ctx{s};
        auto v = LrFactored::parse(ctx, fa);
        REQUIRE(v.has_value());
        CHECK(*v == expected);
        CHECK(ctx.ended());
    }

    LrMutualActions ma;
    for (const auto& [text, expected] : {std::pair{"x", 0}, {"xm", 1}, {"xmm", 2}, {"xmmmm", 4}}) {
        std::string s = text;
        peg::Context<char> ctx{s};
        auto v = LrMutual::parse(ctx, ma);
        REQUIRE(v.has_value());
        CHECK(*v == expected);
        CHECK(ctx.ended());
    }
}

TEST_CASE("LR R3: longest match, fixed point, zero-width seed and regressed round")
{
    EmptyActions ea;
    for (const auto& [text, end] : {std::pair{"n", 1u}, {"n+", 2u}, {"n++", 3u}, {"n+++", 4u}}) {
        std::string s = text;
        peg::Context<char> ctx{s};
        auto v = LrFixedPoint::parse(ctx, ea);
        REQUIRE(v.has_value());
        CHECK(v->start == 0u);
        CHECK(v->end == 1u);      // transparent value is the tok_lit leaf span
        CHECK(ctx.mark() == end); // recognition consumed the longest growth
        CHECK(ctx.ended());

        peg::Context<char> pctx{s};
        auto parsed = LrFixedPoint::parse(pctx);
        REQUIRE(static_cast<bool>(parsed));
        CHECK(parsed.root().source_end() == end); // published entry span is longest match
    }
    {
        std::string s = "n";
        peg::Context<char> ctx{s};
        auto v = LrFixedPoint::parse(LrFixedPoint::fixed, ctx, ea);
        REQUIRE(v.has_value());
        CHECK(v->end == 1u);
        CHECK(ctx.mark() == 1u);
    }
    {
        std::string s = "";
        peg::Context<char> ctx{s};
        auto v = LrFixedPoint::parse(LrFixedPoint::empty_root, ctx, ea);
        REQUIRE(v.has_value());
        CHECK(v->start == 0u);
        CHECK(v->end == 0u);
    }
}

TEST_CASE("LR R3: cut/commit and Abort supersede provisional best")
{
    LrCutActions ca;
    {
        std::string s = "1+2+3+4";
        peg::Context<char> ctx{s};
        auto v = LrCut::parse(ctx, ca);
        REQUIRE(v.has_value());
        CHECK(*v == 10);
        CHECK(ctx.ended());
    }
    {
        std::string s = "1+2+";
        std::string s2 = s, s3 = s;
        peg::Context<char> full{s};
        auto f = LrCut::parse(full, ca);
        CHECK_FALSE(f.has_value());
        CHECK(full.mark() == 0u);
        CHECK(full.has_error());
        auto d1 = full.take_error();
        REQUIRE(d1.has_value());
        CHECK_FALSE(full.has_error());

        peg::Context<char, void, peg::diag_single> single{s2};
        LrCutActions ca2;
        CHECK_FALSE(LrCut::parse(single, ca2).has_value());
        auto d2 = single.take_error();
        REQUIRE(d2.has_value());
        CHECK(d1->position() == d2->position());

        peg::Context<char, void, peg::diag_none> none{s3};
        LrCutActions ca3;
        CHECK_FALSE(LrCut::parse(none, ca3).has_value());
        CHECK(!none.take_error().has_value());
    }
}

TEST_CASE("LR R3: Actions run once on accepted path in left-to-right order")
{
    std::vector<std::string> events;
    OrderActions actions{&events};
    {
        std::string s = "1+2+3";
        peg::Context<char> ctx{s};
        auto parsed = LrOrder::parse(ctx);
        REQUIRE(parsed);
        CHECK(events.empty());
        const int v1 = parsed.reduce(actions);
        CHECK(v1 == 6);
        CHECK(events == std::vector<std::string>{"n", "r", "n", "m", "r", "n", "m", "r", "t"});

        std::vector<std::string> events2;
        OrderActions actions2{&events2};
        CHECK(parsed.reduce(actions2) == v1);
        CHECK(events2 == events);
    }
    {
        std::vector<std::string> shortcut_events;
        OrderActions shortcut_actions{&shortcut_events};
        std::string s = "1+2+3";
        peg::Context<char> ctx{s};
        auto v = LrOrder::parse(ctx, shortcut_actions);
        REQUIRE(v.has_value());
        CHECK(*v == 6);
        CHECK(shortcut_events ==
              std::vector<std::string>{"n", "r", "n", "m", "r", "n", "m", "r", "t"});
    }
    {
        events.clear();
        std::string bad = "1+";
        peg::Context<char> ctx{bad};
        CHECK_FALSE(LrOrder::parse(ctx, actions).has_value());
        CHECK(events.empty());
    }
}

TEST_CASE("LR R3: long chains typed/fixed reduce and 5000-term non-recursive seal")
{
    for (const std::size_t terms : {std::size_t{2}, std::size_t{150}, std::size_t{200}}) {
        std::string s = "1";
        for (std::size_t i = 1; i < terms; ++i) {
            s += "+1";
        }
        LrIndirectActions la;
        peg::Context<char> ctx{s};
        auto v = LrIndirect::parse(ctx, la);
        REQUIRE(v.has_value());
        CHECK(*v == terms);

        FixedLongActions fa;
        peg::Context<char> fctx{s};
        auto fv = LrIndirect::parse(fctx, fa);
        REQUIRE(fv.has_value());
        CHECK(*fv == static_cast<long long>(terms));

        // One sealed table serving multiple consumers sequentially (typed + fixed).
        peg::Context<char> sctx{s};
        auto parsed = LrIndirect::parse(sctx);
        REQUIRE(parsed);
        LrIndirectActions la2;
        FixedLongActions fa2;
        CHECK(parsed.reduce(la2) == static_cast<int>(terms));
        CHECK(parsed.reduce(fa2) == static_cast<long long>(terms));
        CHECK(parsed.reduce(la2) == static_cast<int>(terms));
        check_dag_no_cycle(parsed.table());
    }

    std::string big = "1";
    constexpr std::size_t terms = 5000;
    for (std::size_t i = 1; i < terms; ++i) {
        big += "+1";
    }
    {
        peg::Context<char> ctx{big};
        CHECK(LrIndirect::recognize(ctx));
        CHECK(ctx.ended());
    }
    {
        peg::Context<char> ctx{big};
        auto parsed = LrIndirect::parse(ctx);
        REQUIRE(parsed);
        CHECK(parsed.table().invariants_hold());
        check_dag_no_cycle(parsed.table());
        check_cursors_consume_all(parsed.table());

        // Iterative child-chain traversal: more chain down to number base.
        std::size_t levels = 0;
        EntryView cur = parsed.root();
        while (cur.rule() != peg::grammar_rule_id<LrIndirect, LrIndirect::number_tag>()) {
            EntryView next_child{};
            for (const auto& bi : cur.body()) {
                if (bi.kind() == BodyItemKind::child) {
                    next_child = parsed.table().view(bi.child_ref());
                    break; // leftmost child is the left-spine predecessor
                }
            }
            REQUIRE(next_child.valid());
            cur = next_child;
            ++levels;
            REQUIRE(levels < 4 * terms + 10);
        }
        CHECK(levels == 2 * terms);
        CHECK(cur.source_end() >= 1u);
    }
}

template<class Diag>
void check_throw_reuse(int throw_on)
{
    using Ctx = peg::Context<char, BombUser, Diag>;
    std::string s = "a+b+b+b";
    Ctx ctx{s, BombUser{0, throw_on}};
    peg::RecognitionTable table;
    CHECK_THROWS_AS(
        (peg::detail::rec::recognize_into_table<LrThrow, LrThrow::root_tag, Ctx, true>(ctx, table)),
        std::runtime_error);
    CHECK(table.invariants_hold());
    CHECK(table.open_rule_count() == 0u);
    CHECK(table.scratch_size() == 0u);
    CHECK(table.scope_depth() == 0u);
    CHECK(table.lr_head_count() == 0u);
    CHECK(table.memo_buckets().empty());
    CHECK(table.entry_count() == 0u);

    ctx.user().throw_on = 999;
    ctx.reset(0);
    CHECK((
        peg::detail::rec::recognize_into_table<LrThrow, LrThrow::root_tag, Ctx, true>(ctx, table)));
    CHECK(ctx.ended());
    CHECK(table.invariants_hold());

    ctx.reset(0);
    LrThrowActions ta;
    auto v = LrThrow::parse(ctx, ta);
    REQUIRE(v.has_value());
    CHECK(*v == 3);

    table.clear();
    CHECK(table.invariants_hold());
    ctx.reset(0);
    CHECK((peg::detail::rec::recognize_into_table<LrThrow, LrThrow::root_tag, Ctx, false>(ctx,
                                                                                          table)));
    CHECK(table.body_storage_size() == 0u);
}

TEST_CASE("LR R3: exception during growth rounds cleans table/context and allows reuse")
{
    for (const int throw_on : {1, 2, 3}) {
        check_throw_reuse<peg::diag_full>(throw_on);
        check_throw_reuse<peg::diag_single>(throw_on);
        check_throw_reuse<peg::diag_none>(throw_on);
    }
}

struct LrSeedThrowG : peg::grammar<LrSeedThrowG>
{
    RULE(term)
    {
        return matcher([](auto& ctx, peg::Span sp) -> std::optional<peg::Span> {
            if (sp.start < ctx.input_size() && ctx.at(sp.start) == 'a') {
                ++ctx.user().calls;
                if (ctx.user().calls == ctx.user().throw_on) {
                    throw std::runtime_error{"lr-seed-throw"};
                }
                return peg::Span{sp.start, sp.start + 1};
            }
            return std::nullopt;
        });
    };
    RULE(more) { return root >> ch('+') >> term; };
    RULE(root) { return more | term; };
    PEG_START(root);
};

template<bool Build, class Diag>
void check_lr_local_catch_seed()
{
    using Ctx = peg::Context<char, BombUser, Diag>;
    std::string s = "a";
    Ctx ctx{s, BombUser{0, 1}};
    ctx.begin_parse();
    peg::RecognitionTable table;
    table.set_position(ctx.mark());
    peg::RecognizerContext<Ctx> rctx{&ctx, &table};
    bool threw = false;
    try {
        (void)peg::detail::rec::recognize_rule<LrSeedThrowG, LrSeedThrowG::root_tag, Build>(rctx);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(ctx.mark() == 0u);
    CHECK(table.open_rule_count() == 0u);
    CHECK(table.lr_head_count() == 0u);
    CHECK(table.invariants_hold());
    CHECK(table.memo_buckets().invariants_hold(table.entries()));
    for (const auto& e : table.entries()) {
        CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::lr_seed));
        CHECK(peg::status_of(e.flags) != MatchStatus::evaluating);
    }

    ctx.user().throw_on = 999;
    ctx.reset(0);
    REQUIRE(
        (peg::detail::rec::recognize_into_table<LrSeedThrowG, LrSeedThrowG::root_tag, Ctx, true>(
            ctx, table)));
    CHECK(ctx.ended());
    CHECK(table.invariants_hold());
}

template<bool Build, class Diag>
void check_lr_local_catch_grow(int throw_on)
{
    using Ctx = peg::Context<char, BombUser, Diag>;
    std::string s = "a+b+b";
    Ctx ctx{s, BombUser{0, throw_on}};
    ctx.begin_parse();
    peg::RecognitionTable table;
    table.set_position(ctx.mark());
    peg::RecognizerContext<Ctx> rctx{&ctx, &table};
    bool threw = false;
    try {
        (void)peg::detail::rec::recognize_rule<LrThrow, LrThrow::root_tag, Build>(rctx);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);
    CHECK(ctx.mark() == 0u);
    CHECK(table.open_rule_count() == 0u);
    CHECK(table.lr_head_count() == 0u);
    CHECK(table.invariants_hold());
    CHECK(table.memo_buckets().invariants_hold(table.entries()));
    for (const auto& e : table.entries()) {
        CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::lr_seed));
        CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::lr_reentered));
        CHECK(peg::status_of(e.flags) != MatchStatus::evaluating);
    }

    // Unwound best is not re-stamped by LrBestFlagGuard: its older round loses to
    // this grow round's invalidation threshold, so next lookup evicts it as stale.
    const RuleId root_id = peg::grammar_rule_id<LrThrow, LrThrow::root_tag>();
    table.set_position(0);
    ctx.reset(0);
    const peg::RuleLookup lk = table.lookup_or_open(root_id, 0);
    REQUIRE(lk.owns_evaluation());
    table.fail(lk.entry, MatchStatus::fail);
    table.unlink_from_memo(lk.entry);
    CHECK(table.invariants_hold());

    ctx.user().throw_on = 999;
    ctx.reset(0);
    REQUIRE((
        peg::detail::rec::recognize_into_table<LrThrow, LrThrow::root_tag, Ctx, true>(ctx, table)));
    CHECK(ctx.ended());
    CHECK(table.invariants_hold());

    // Fresh local catch followed by immediate reuse of the non-empty table with
    // no manual memo cleanup: stale partial best must evict lazily on lookup.
    table.clear();
    ctx.user() = BombUser{0, throw_on};
    ctx.reset(0);
    ctx.begin_parse();
    table.set_position(ctx.mark());
    peg::RecognizerContext<Ctx> rctx2{&ctx, &table};
    bool threw_again = false;
    try {
        (void)peg::detail::rec::recognize_rule<LrThrow, LrThrow::root_tag, Build>(rctx2);
    } catch (const std::runtime_error&) {
        threw_again = true;
    }
    REQUIRE(threw_again);
    CHECK(table.invariants_hold());
    CHECK(table.entry_count() > 0u);
    ctx.user().throw_on = 999;
    ctx.reset(0);
    REQUIRE((
        peg::detail::rec::recognize_into_table<LrThrow, LrThrow::root_tag, Ctx, true>(ctx, table)));
    CHECK(ctx.ended());
    CHECK(table.invariants_hold());
}

TEST_CASE(
    "LR R3: local catch without recognize_into_table keeps invariants and evicts partial best")
{
    check_lr_local_catch_seed<true, peg::diag_full>();
    check_lr_local_catch_seed<false, peg::diag_full>();
    check_lr_local_catch_seed<true, peg::diag_none>();
    check_lr_local_catch_seed<false, peg::diag_none>();
    for (const int throw_on : {1, 2}) {
        check_lr_local_catch_grow<true, peg::diag_full>(throw_on);
        check_lr_local_catch_grow<false, peg::diag_full>(throw_on);
        check_lr_local_catch_grow<true, peg::diag_none>(throw_on);
        check_lr_local_catch_grow<false, peg::diag_none>(throw_on);
    }
}

TEST_CASE("LR R3: non-growing candidate stays an unlinked body-less orphan")
{
    std::string s = "1+2+3+4";
    peg::Context<char> ctx{s};
    peg::RecognitionTable table;
    REQUIRE((peg::detail::rec::
                 recognize_into_table<LrIndirect, LrIndirect::root_tag, peg::Context<char>, true>(
                     ctx, table)));
    CHECK(table.invariants_hold());

    const RuleId root_id = peg::grammar_rule_id<LrIndirect, LrIndirect::root_tag>();
    const EntryRef best_root = table.find_memo(root_id, 0);
    REQUIRE(!best_root.is_nil());
    std::vector<bool> child_referenced(table.entry_count(), false);
    for (std::size_t i = 0; i < table.entry_count(); ++i) {
        for (const auto& bi : table.view(EntryRef{i}).body()) {
            if (bi.kind() == BodyItemKind::child) {
                child_referenced[bi.child_ref().value()] = true;
            }
        }
    }
    std::size_t match_versions = 0;
    std::size_t discarded_fail = 0;
    std::size_t sum_match_body = 0;
    for (std::size_t i = 0; i < table.entry_count(); ++i) {
        const auto& e = table.entries()[i];
        if (peg::status_of(e.flags) == MatchStatus::match) {
            sum_match_body += e.body_count;
        }
        if (e.rule == root_id && e.source_begin == 0) {
            if (peg::status_of(e.flags) == MatchStatus::match) {
                ++match_versions;
            } else {
                CHECK(peg::status_of(e.flags) == MatchStatus::fail);
                ++discarded_fail;
                CHECK(EntryRef{i} != best_root);
                CHECK_FALSE(child_referenced[i]);
                CHECK(e.body_count == 0u);
                CHECK(e.source_end == e.source_begin);
                CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::memo_linked));
                CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::lr_seed));
                CHECK(e.memo_next.is_nil());
            }
        }
    }
    CHECK(match_versions == 4u);
    CHECK(discarded_fail == 1u);
    CHECK(table.body_storage_size() == sum_match_body);
}

TEST_CASE("LR R3: unique live memo version per key and old versions referenced by child")
{
    std::string s = "1+2+3+4";
    peg::Context<char, void, peg::diag_full> ctx{s};
    peg::RecognitionTable table;
    CHECK((peg::detail::rec::
               recognize_into_table<LrIndirect, LrIndirect::root_tag, decltype(ctx), true>(ctx,
                                                                                           table)));
    CHECK(table.invariants_hold());

    const RuleId root_id = peg::grammar_rule_id<LrIndirect, LrIndirect::root_tag>();
    std::size_t root_versions = 0;
    std::size_t child_links_to_old = 0;
    const EntryRef best_root = table.find_memo(root_id, 0);
    REQUIRE(!best_root.is_nil());
    const std::size_t best_end = table.entry(best_root).source_end;
    CHECK(best_end == s.size());

    for (std::size_t i = 0; i < table.entry_count(); ++i) {
        const auto& e = table.entries()[i];
        const EntryRef ref{i};
        if (peg::has_flag(e.flags, EntryFlags::memo_linked)) {
            CHECK(table.find_memo(e.rule, e.source_begin) == ref);
        }
        // Every child BodyItem points to an existing match entry; child links of
        // enclosing rules (e.g. more) reference earlier root versions.
        for (const auto& bi : table.view(ref).body()) {
            if (bi.kind() == BodyItemKind::child) {
                const EntryRef cr = bi.child_ref();
                REQUIRE_FALSE(cr.is_nil());
                CHECK(table.view(cr).status() == MatchStatus::match);
                const auto& ce = table.entry(cr);
                if (ce.rule == root_id && ce.source_begin == 0 && ce.source_end < best_end) {
                    ++child_links_to_old;
                }
            }
        }
        if (e.rule == root_id && e.source_begin == 0) {
            if (peg::status_of(e.flags) == MatchStatus::fail) {
                // Discarded non-growing/failed candidates are never swapped into
                // memo or referenced by a parent body; they stay empty fail entries.
                CHECK(ref != best_root);
                CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::memo_linked));
                CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::lr_seed));
                CHECK(e.memo_next.is_nil());
                CHECK(e.body_count == 0u);
            } else {
                ++root_versions;
                if (ref != best_root) {
                    CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::memo_linked));
                    CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::lr_seed));
                    CHECK(e.memo_next.is_nil());
                    CHECK(peg::status_of(e.flags) == MatchStatus::match);
                    CHECK(e.source_end < best_end);
                    CHECK(e.body_count > 0u);
                    // Old version body remains intact and viewable/reduces via child cursor.
                    EntryView old_view = table.view(ref);
                    CHECK(old_view.body().size() > 0u);
                }
            }
        }
    }
    CHECK(root_versions >= 2u);
    CHECK(child_links_to_old >= 1u);

    // Old non-best versions are reachable from best via child links and reduce cleanly.
    {
        std::vector<EntryRef> st{best_root};
        std::vector<bool> seen(table.entry_count(), false);
        std::vector<EntryRef> old_reachable;
        while (!st.empty()) {
            const EntryRef r = st.back();
            st.pop_back();
            if (seen[r.value()]) {
                continue;
            }
            seen[r.value()] = true;
            if (r != best_root && table.entry(r).rule == root_id &&
                table.entry(r).source_begin == 0) {
                old_reachable.push_back(r);
            }
            for (const auto& bi : table.view(r).body()) {
                if (bi.kind() == BodyItemKind::child) {
                    st.push_back(bi.child_ref());
                }
            }
        }
        REQUIRE_FALSE(old_reachable.empty());
        LrIndirectActions red_actions;
        for (const EntryRef old_ref : old_reachable) {
            const EntryView ov = table.view(old_ref);
            std::string span_text =
                s.substr(ov.source_begin(), ov.source_end() - ov.source_begin());
            int expected_sum = 0;
            for (char ch : span_text) {
                if (ch >= '0' && ch <= '9') {
                    expected_sum += ch - '0';
                }
            }
            const int got = peg::detail::reduce_rule_root<LrIndirect, LrIndirect::root_tag>(
                ov, ctx, red_actions);
            CHECK(got == expected_sum);
        }
    }

    // Subsequent lookup on the same table hits best_root without re-evaluating.
    const std::size_t entries_before = table.entry_count();
    const peg::RuleLookup lk = table.lookup_or_open(root_id, 0);
    CHECK(lk.matched());
    CHECK(lk.entry == best_root);
    CHECK(table.entry_count() == entries_before);
    CHECK(table.invariants_hold());
}

TEST_CASE("LR R3: Build vs Drop entry metadata parity and Drop body layout")
{
    const std::vector<std::string> inputs = {
        "1", "1+2+3", "1+2+", "1+2+3+4+5", "c", "cb", "cbc", "cbca"};
    for (const std::string& s : inputs) {
        {
            peg::Context<char> c1{s};
            peg::Context<char> c2{s};
            peg::RecognitionTable t1, t2;
            const bool b1 = peg::detail::rec::
                recognize_into_table<LrIndirect, LrIndirect::root_tag, peg::Context<char>, true>(
                    c1, t1);
            const bool b2 = peg::detail::rec::
                recognize_into_table<LrIndirect, LrIndirect::root_tag, peg::Context<char>, false>(
                    c2, t2);
            CHECK(b1 == b2);
            CHECK(c1.mark() == c2.mark());
            CHECK(t1.entry_count() == t2.entry_count());
            REQUIRE(t1.entries().size() == t2.entries().size());
            for (std::size_t i = 0; i < t1.entries().size(); ++i) {
                const auto& e1 = t1.entries()[i];
                const auto& e2 = t2.entries()[i];
                CHECK(e1.rule == e2.rule);
                CHECK(e1.source_begin == e2.source_begin);
                CHECK(e1.source_end == e2.source_end);
                CHECK(peg::status_of(e1.flags) == peg::status_of(e2.flags));
                CHECK(e2.body_count == 0u);
            }
            CHECK(t2.body_storage_size() == 0u);
            CHECK(t1.invariants_hold());
            CHECK(t2.invariants_hold());
        }
        {
            peg::Context<char> c1{s};
            peg::Context<char> c2{s};
            peg::RecognitionTable t1, t2;
            const bool b1 = peg::detail::rec::
                recognize_into_table<NestedHeadG, NestedHeadG::root_tag, peg::Context<char>, true>(
                    c1, t1);
            const bool b2 = peg::detail::rec::
                recognize_into_table<NestedHeadG, NestedHeadG::root_tag, peg::Context<char>, false>(
                    c2, t2);
            CHECK(b1 == b2);
            CHECK(c1.mark() == c2.mark());
            CHECK(t1.entry_count() == t2.entry_count());
            for (std::size_t i = 0; i < t1.entries().size(); ++i) {
                const auto& e1 = t1.entries()[i];
                const auto& e2 = t2.entries()[i];
                CHECK(e1.rule == e2.rule);
                CHECK(e1.source_begin == e2.source_begin);
                CHECK(e1.source_end == e2.source_end);
                CHECK(peg::status_of(e1.flags) == peg::status_of(e2.flags));
            }
            CHECK(t2.body_storage_size() == 0u);
            CHECK(t1.invariants_hold());
            CHECK(t2.invariants_hold());
        }
    }
}

TEST_CASE("LR R3: lazy invalidation threshold and survivor re-stamping on table")
{
    peg::RecognitionTable t;
    const RuleId rule_a{9101};
    const RuleId rule_b{9102};

    // Round 0: rule_a @0 settles match at end 1 and finishes head (end_lr_head refreshes round).
    auto lk_a = t.lookup_or_open(rule_a, 0);
    REQUIRE(!lk_a.matched());
    t.mark_lr_anchor(lk_a.entry);
    t.succeed(lk_a.entry, 1);
    t.end_lr_head(lk_a.entry);
    CHECK(t.invariants_hold());

    // note_invalidation(0) bumps m_lr_round above rule_a's entry round: stale lookup evicts it.
    t.note_invalidation(0);
    const RuleId rule_c{9103};
    auto lk_c = t.lookup_or_open(
        rule_c, 0); // opens unrelated key; create settled survivor B after invalidation
    t.succeed(lk_c.entry, 1);

    auto lk_b = t.lookup_or_open(rule_b, 0);
    REQUIRE(!lk_b.matched());
    t.succeed(lk_b.entry, 1);
    t.end_lr_head(lk_b.entry); // refreshes entry_round of rule_b to current m_lr_round

    // rule_a was created before note_invalidation and never refreshed -> lazily evicted on lookup.
    auto lk_a_stale = t.lookup_or_open(rule_a, 0);
    CHECK(!lk_a_stale.matched()); // miss because evicted as stale (reopened new evaluating entry)
    t.fail(lk_a_stale.entry, MatchStatus::fail);

    // rule_b was refreshed at end_lr_head -> survives subsequent lookups without eviction.
    const std::size_t count_before = t.entry_count();
    auto lk_b_hit = t.lookup_or_open(rule_b, 0);
    CHECK(lk_b_hit.matched());
    CHECK(lk_b_hit.entry == lk_b.entry);
    CHECK(t.entry_count() == count_before);
    CHECK(t.invariants_hold());

    // lr_head_starts clamp lowest_reach to the minimum active LR head start.
    t.push_lr_head_start(0);
    const std::size_t reach_with_head = t.lowest_reach();
    CHECK(reach_with_head <= 0u);
    t.pop_lr_head_start();
    CHECK(t.lr_head_count() == 0u);
    t.clear();
    CHECK(t.invariants_hold());
}

#ifndef PEGLIB_TEST_DATA_DIR
#define PEGLIB_TEST_DATA_DIR "."
#endif

TEST_CASE("LR R3: FileSource paged input cross-page LR growth and cut release_before")
{
    const std::string path = std::string{PEGLIB_TEST_DATA_DIR} + "/r3_lr_paged_source.txt";
    const std::string content = "1+2+3+4";
    {
        {
            std::ofstream os(path, std::ios::binary | std::ios::trunc);
            REQUIRE(os.is_open());
            os << content;
        }
    }

    {
        peg::Context<char> ctx = peg::from_file<char, 4>(path);
        PagedActions actions;
        auto v = PagedLR::parse(ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 10);
        CHECK(ctx.ended());

        peg::Context<char> rctx = peg::from_file<char, 4>(path);
        CHECK(PagedLR::recognize(rctx));
        CHECK(rctx.ended());
    }

    std::remove(path.c_str());
}

} // namespace
