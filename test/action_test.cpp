// Typed SemanticActions tests on RecognitionTable: fixed `(Span, body args...)`
// Reducer contract, value shapes, seed priority and anchor conversion,
// separated_list and transparent modes, move-only values, failure zero-Actions,
// exception reuse, LR reduction, class templates and large AST shapes.
#include "doctest.h"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "support.hpp"

namespace
{

struct PEG_GRAMMAR(LeafVals)
{
    RULE(tok_char) { return tok(digit); };
    RULE(tok_lit_r, std::string) { return tok_lit("ab"); };
    RULE(void_body) { return ch('x') >> +digit; };
    RULE(seq_two) { return tok(digit) >> tok(alpha); };
    RULE(seq_void_drop) { return ch('!') >> tok(digit) >> ch('?'); };
    RULE(star_val) { return *tok(digit); };
    RULE(plus_val) { return +tok(alpha); };
    RULE(times_val) { return std::size_t{2} * tok(digit); };
    RULE(opt_val) { return -tok(digit); };
    RULE(opt_void) { return -ch('z'); };
    RULE(alt_rules, std::string) { return tok(digit) | tok_lit("xy"); };
    RULE(commit_wrap) { return commit(tok(digit) >> ch('!')); };
    RULE(attempt_wrap) { return attempt(tok(digit) >> ch('z')); };
    PEG_START(tok_char);
};

struct LeafActions
{
    const peg::Context<char>* input;
    int* calls = nullptr;

    struct TokCharR
    {
        using result_type = int;
        int* calls;
        int operator()(peg::Span, char c) const
        {
            if (calls) {
                ++*calls;
            }
            return c - '0';
        }
    };
    struct TokLitR
    {
        using result_type = std::string;
        const peg::Context<char>* input;
        std::string operator()(peg::Span, peg::Span inner) const { return input->slice(inner); }
    };
    struct VoidR
    {
        using result_type = int;
        int operator()(peg::Span sp) const { return static_cast<int>(sp.end - sp.start); }
    };
    struct TwoR
    {
        using result_type = std::string;
        std::string operator()(peg::Span, char a, char b) const { return std::string{a, b}; }
    };
    struct OneCharR
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct VecLenR
    {
        using result_type = std::size_t;
        std::size_t operator()(peg::Span, std::vector<char> v) const { return v.size(); }
    };
    struct VecStrR
    {
        using result_type = std::string;
        std::string operator()(peg::Span, std::vector<char> v) const
        {
            return std::string(v.begin(), v.end());
        }
    };
    struct OptCharR
    {
        using result_type = int;
        int operator()(peg::Span, std::optional<char> c) const { return c ? (*c - '0') : -1; }
    };
    struct BoolR
    {
        using result_type = bool;
        bool operator()(peg::Span) const { return true; }
    };
    struct AltStrR
    {
        using result_type = std::string;
        const peg::Context<char>* input;
        std::string operator()(peg::Span, char c) const { return std::string(1, c); }
        std::string operator()(peg::Span, peg::Span inner) const { return input->slice(inner); }
    };

    TokCharR reducer(LeafVals::tok_char_tag) { return {calls}; }
    TokLitR reducer(LeafVals::tok_lit_r_tag) { return {input}; }
    VoidR reducer(LeafVals::void_body_tag) { return {}; }
    TwoR reducer(LeafVals::seq_two_tag) { return {}; }
    OneCharR reducer(LeafVals::seq_void_drop_tag) { return {}; }
    OneCharR reducer(LeafVals::commit_wrap_tag) { return {}; }
    OneCharR reducer(LeafVals::attempt_wrap_tag) { return {}; }
    VecLenR reducer(LeafVals::star_val_tag) { return {}; }
    VecStrR reducer(LeafVals::plus_val_tag) { return {}; }
    VecStrR reducer(LeafVals::times_val_tag) { return {}; }
    OptCharR reducer(LeafVals::opt_val_tag) { return {}; }
    BoolR reducer(LeafVals::opt_void_tag) { return {}; }
    AltStrR reducer(LeafVals::alt_rules_tag) { return {input}; }
};

} // namespace

TEST_CASE("action: typed Reducer leaf and sequence value shapes")
{
    const std::string in = "7";
    peg::Context ctx{in};
    LeafActions actions{&ctx};
    auto v = LeafVals::parse(LeafVals::tok_char, ctx, actions);
    REQUIRE(v.has_value());
    CHECK(*v == 7);

    const std::string ab = "ab";
    peg::Context abctx{ab};
    LeafActions ab_actions{&abctx};
    CHECK(LeafVals::parse(LeafVals::tok_lit_r, abctx, ab_actions) ==
          std::optional<std::string>{"ab"});

    std::string vbody = "x123";
    peg::Context vbctx{vbody};
    auto vv = LeafVals::parse(LeafVals::void_body, vbctx, actions);
    REQUIRE(vv.has_value());
    CHECK(*vv == 4);

    std::string two = "2a";
    peg::Context twoctx{two};
    CHECK(LeafVals::parse(LeafVals::seq_two, twoctx, actions) == std::optional<std::string>{"2a"});

    std::string drop = "!5?";
    peg::Context dropctx{drop};
    CHECK(LeafVals::parse(LeafVals::seq_void_drop, dropctx, actions) == std::optional<int>{5});

    std::string star = "123";
    peg::Context starctx{star};
    CHECK(LeafVals::parse(LeafVals::star_val, starctx, actions) == std::optional<std::size_t>{3});

    std::string plus = "xyz";
    peg::Context plusctx{plus};
    CHECK(LeafVals::parse(LeafVals::plus_val, plusctx, actions) ==
          std::optional<std::string>{"xyz"});

    std::string times = "12";
    peg::Context tctx{times};
    CHECK(LeafVals::parse(LeafVals::times_val, tctx, actions) == std::optional<std::string>{"12"});
}

TEST_CASE("action: optional, alternation branch overloads, commit and attempt")
{
    {
        std::string s = "5";
        LeafActions ea{nullptr};
        peg::Context ctx{s};
        CHECK(LeafVals::parse(LeafVals::opt_val, ctx, ea) == std::optional<int>{5});
        std::string empty;
        peg::Context ectx{empty};
        CHECK(LeafVals::parse(LeafVals::opt_val, ectx, ea) == std::optional<int>{-1});
    }
    {
        std::string s = "";
        peg::Context ctx{s};
        LeafActions ea{&ctx};
        CHECK(LeafVals::parse(LeafVals::opt_void, ctx, ea) == std::optional<bool>{true});
    }
    {
        std::string s = "8";
        peg::Context ctx{s};
        LeafActions ea{&ctx};
        CHECK(LeafVals::parse(LeafVals::alt_rules, ctx, ea) == std::optional<std::string>{"8"});
        std::string s2 = "xy";
        peg::Context ctx2{s2};
        LeafActions ea2{&ctx2};
        CHECK(LeafVals::parse(LeafVals::alt_rules, ctx2, ea2) == std::optional<std::string>{"xy"});
    }
    {
        std::string s = "3!";
        peg::Context ctx{s};
        LeafActions ea{&ctx};
        CHECK(LeafVals::parse(LeafVals::commit_wrap, ctx, ea) == std::optional<int>{3});
    }
    {
        std::string s = "4z";
        peg::Context ctx{s};
        LeafActions ea{&ctx};
        CHECK(LeafVals::parse(LeafVals::attempt_wrap, ctx, ea) == std::optional<int>{4});
    }
}

namespace
{

struct PEG_GRAMMAR(SepListG)
{
    RULE(item, int) { return tok(digit); };
    RULE(csv) { return item >> *(ch(',') >> item); };
    PEG_START(csv);
};

struct CsvActions
{
    int item_calls = 0;
    int list_calls = 0;

    auto reducer(SepListG::item_tag)
    {
        struct R
        {
            using result_type = int;
            int* calls;
            int operator()(peg::Span, char c) const
            {
                ++*calls;
                return c - '0';
            }
        };
        return R{&item_calls};
    }

    auto reducer(SepListG::csv_tag)
    {
        struct R
        {
            using result_type = int;
            int* list_calls;
            int operator()(peg::Span, std::vector<int> vals) const
            {
                ++*list_calls;
                int sum = 0;
                for (int v : vals) {
                    sum += v;
                }
                return sum;
            }
        };
        return R{&list_calls};
    }
};

} // namespace

TEST_CASE("action: separated_list mode passes one flat vector once per list rule")
{
    std::string s = "1,2,3,4";
    peg::Context ctx{s};
    CsvActions actions;
    auto v = SepListG::parse(ctx, actions);
    REQUIRE(v.has_value());
    CHECK(*v == 10);
    CHECK(actions.list_calls == 1);
    CHECK(actions.item_calls == 4);

    ctx.reset(0);
    auto parsed = SepListG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    CsvActions a2;
    static_assert(std::is_same_v<decltype(parsed.reduce(a2)), int>);
    CHECK(parsed.reduce(a2) == 10);
    CHECK(a2.list_calls == 1);
    CHECK(a2.item_calls == 4);
}

namespace
{

struct PEG_GRAMMAR(SeedTypes)
{
    RULE(anchored, long long) { return ch('a'); };
    RULE(typed_seed) { return ch('a'); };
    RULE(ro_seed) { return eps; };
    RULE(transparent_void, int) { return eps; };
    RULE(comma_map, std::map<std::string, int>) { return eps; };
    PEG_START(anchored);
};

struct SeedActions
{
    struct IntR
    {
        using result_type = int;
        int operator()(peg::Span) const { return 7; }
    };
    struct ExplicitShort
    {
        short operator()(peg::Span) const { return short{9}; }
    };
    IntR reducer(SeedTypes::anchored_tag) { return {}; }
    ExplicitShort reducer(SeedTypes::typed_seed_tag) { return {}; }
    peg::ResultOnlyReducer<std::string> reducer(SeedTypes::ro_seed_tag) { return {}; }
    peg::ResultOnlyReducer<int> reducer(SeedTypes::transparent_void_tag) { return {}; }
};

using CtxChar = peg::Context<char>;
static_assert(peg::TypedRuleFor<SeedTypes, SeedTypes::anchored_tag, SeedActions, CtxChar>);
static_assert(peg::TypedRuleFor<SeedTypes, SeedTypes::typed_seed_tag, SeedActions, CtxChar>);
static_assert(peg::TypedRuleFor<SeedTypes, SeedTypes::ro_seed_tag, SeedActions, CtxChar>);
static_assert(peg::TypedRuleFor<SeedTypes, SeedTypes::transparent_void_tag, SeedActions, CtxChar>);
static_assert(peg::TypedRuleFor<SeedTypes, SeedTypes::comma_map_tag, SeedActions, CtxChar>);
static_assert(std::is_same_v<
              peg::rule_semantic_value_t<SeedTypes, SeedTypes::anchored_tag, SeedActions, CtxChar>,
              long long>);
static_assert(
    std::is_same_v<
        peg::rule_semantic_value_t<SeedTypes, SeedTypes::typed_seed_tag, SeedActions, CtxChar>,
        short>);

} // namespace

TEST_CASE("action: seed priority and static_cast conversion to declared R")
{
    std::string s = "a";
    peg::Context ctx{s};
    SeedActions actions;
    auto a = SeedTypes::parse(SeedTypes::anchored, ctx, actions);
    REQUIRE(a.has_value());
    CHECK(*a == 7LL);

    ctx.reset(0);
    auto t = SeedTypes::parse(SeedTypes::typed_seed, ctx, actions);
    REQUIRE(t.has_value());
    CHECK(*t == short{9});

    ctx.reset(0);
    auto r = SeedTypes::parse(SeedTypes::ro_seed, ctx, actions);
    REQUIRE(r.has_value());
    CHECK(r->empty());

    ctx.reset(0);
    auto tv = SeedTypes::parse(SeedTypes::transparent_void, ctx, actions);
    REQUIRE(tv.has_value());
    CHECK(*tv == 0);

    ctx.reset(0);
    auto cm = SeedTypes::parse(SeedTypes::comma_map, ctx, actions);
    REQUIRE(cm.has_value());
    CHECK(cm->empty());
}

namespace
{

struct PEG_GRAMMAR(MoveG)
{
    RULE(box_num) { return tok(digit); };
    RULE(pair_move) { return box_num >> box_num; };
    PEG_START(pair_move);
};

struct MoveActions
{
    struct NumR
    {
        using result_type = std::unique_ptr<int>;
        std::unique_ptr<int> operator()(peg::Span, char c) const
        {
            return std::make_unique<int>(c - '0');
        }
    };
    struct PairR
    {
        using result_type = std::unique_ptr<int>;
        std::unique_ptr<int>
        operator()(peg::Span, std::unique_ptr<int> a, std::unique_ptr<int> b) const
        {
            return std::make_unique<int>(*a + *b);
        }
    };
    NumR reducer(MoveG::box_num_tag) { return {}; }
    PairR reducer(MoveG::pair_move_tag) { return {}; }
};

struct PEG_GRAMMAR(ThrowActG)
{
    RULE(n, int) { return tok(digit); };
    RULE(list, int) { return n >> *(ch(',') >> n); };
    PEG_START(list);
};

struct ThrowListActions
{
    int throw_after = 1;
    int calls = 0;

    struct NR
    {
        int* calls;
        int limit;
        int operator()(peg::Span, char c) const
        {
            ++*calls;
            if (*calls == limit) {
                throw std::runtime_error{"reducer boom"};
            }
            return c - '0';
        }
    };
    struct LR
    {
        using result_type = int;
        int operator()(peg::Span, int first, std::vector<int> rest) const
        {
            int s = first;
            for (int v : rest) {
                s += v;
            }
            return s;
        }
    };
    NR reducer(ThrowActG::n_tag) { return {&calls, throw_after}; }
    LR reducer(ThrowActG::list_tag) { return {}; }
};

struct GoodListActions
{
    struct NR
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct LR
    {
        using result_type = int;
        int operator()(peg::Span, int f, std::vector<int> r) const
        {
            int s = f;
            for (int x : r) {
                s += x;
            }
            return s;
        }
    };
    NR reducer(ThrowActG::n_tag) { return {}; }
    LR reducer(ThrowActG::list_tag) { return {}; }
};

} // namespace

TEST_CASE("action: move-only results compose through Reducer arguments")
{
    std::string in = "34";
    peg::Context ctx{in};
    MoveActions actions;
    auto v = MoveG::parse(ctx, actions);
    REQUIRE(v.has_value());
    CHECK(**v == 7);
}

TEST_CASE("action: failure runs no Reducer and failed ParseResult reduce throws")
{
    int calls = 0;
    std::string in = "ab";
    peg::Context ctx{in};
    LeafActions actions{&ctx, &calls};
    CHECK_FALSE(LeafVals::parse(LeafVals::seq_void_drop, ctx, actions).has_value());
    CHECK(calls == 0);
    CHECK(ctx.mark() == 0);

    auto failed = LeafVals::parse(LeafVals::seq_void_drop, ctx);
    CHECK_FALSE(static_cast<bool>(failed));
    CHECK_THROWS_AS(failed.reduce(actions), std::logic_error);
    CHECK(calls == 0);
}

TEST_CASE("I5: an exception thrown by a typed Reducer leaves a reusable Context and table")
{
    std::string in = "1,2,3";
    peg::Context ctx{in};
    ThrowListActions bad{2, 0};
    CHECK_THROWS_AS(ThrowActG::parse(ctx, bad), std::runtime_error);
    CHECK(bad.calls == 2);

    ctx.reset(0);
    CHECK(ThrowActG::recognize(ctx));
    ctx.reset(0);
    auto parsed = ThrowActG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));

    GoodListActions good;
    CHECK(parsed.reduce(good) == 6);
    ctx.reset(0);
    CHECK(ThrowActG::parse(ctx, good) == std::optional<int>{6});
}

namespace
{

struct PEG_GRAMMAR(LrAddOnly)
{
    RULE(n, int) { return tok(digit); };
    RULE(e, int) { return (e >> ch('+') >> n) | n; };
    PEG_START(e);
};

struct LrAddActions
{
    struct NR
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct ER
    {
        using result_type = int;
        int operator()(peg::Span, int a, int b) const { return a + b; }
    };
    NR reducer(LrAddOnly::n_tag) { return {}; }
    ER reducer(LrAddOnly::e_tag) { return {}; }
};

struct PEG_GRAMMAR(IndirectLR)
{
    RULE(n, int) { return tok(digit); };
    RULE(more, int) { return root >> ch('+') >> n; };
    RULE(root, int) { return more | n; };
    PEG_START(root);
};

struct IndActions
{
    struct NR
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return c - '0'; }
    };
    struct MR
    {
        using result_type = int;
        int operator()(peg::Span, int a, int b) const { return a + b; }
    };
    NR reducer(IndirectLR::n_tag) { return {}; }
    MR reducer(IndirectLR::more_tag) { return {}; }
};

template<int Base>
struct TplGrammar : peg::grammar<TplGrammar<Base>>
{
    RULE(v) { return peg::tok(peg::digit); };
    PEG_START(v);
};

template<int Base>
struct TplActionsFor
{
    struct R
    {
        using result_type = int;
        int operator()(peg::Span, char c) const { return Base + (c - '0'); }
    };
    R reducer(typename TplGrammar<Base>::v_tag) const { return {}; }
};

} // namespace

TEST_CASE("LR + actions: direct and indirect typed growth")
{
    {
        std::string s = "1+2+3+4";
        peg::Context ctx{s};
        LrAddActions actions;
        auto v = LrAddOnly::parse(ctx, actions);
        REQUIRE(v.has_value());
        CHECK(*v == 10);
        CHECK(ctx.ended());
    }
    {
        IndActions ia;
        std::string s = "1+2+3+4+5";
        peg::Context ctx{s};
        auto v = IndirectLR::parse(ctx, ia);
        REQUIRE(v.has_value());
        CHECK(*v == 15);
        CHECK(ctx.ended());
    }
}

TEST_CASE("grammar: a grammar may be a class template")
{
    std::string s1 = "1";
    peg::Context c1{s1};
    TplActionsFor<1000> a1;
    auto v1 = TplGrammar<1000>::parse(c1, a1);
    REQUIRE(v1.has_value());
    CHECK(*v1 == 1001);

    std::string s2 = "7";
    peg::Context c2{s2};
    TplActionsFor<50> a2;
    auto v2 = TplGrammar<50>::parse(c2, a2);
    REQUIRE(v2.has_value());
    CHECK(*v2 == 57);
}

struct PEG_GRAMMAR(LongAlt)
{
    RULE(ops)
    {
        return tok('!') | tok('"') | tok('#') | tok('$') | tok('%') | tok('&') | tok('\'') |
               tok('(') | tok(')') | tok('*') | tok('+') | tok(',') | tok('-') | tok('.') |
               tok('/') | tok('0') | tok('1') | tok('2') | tok('3') | tok('4') | tok('5') |
               tok('6') | tok('7') | tok('8') | tok('9') | tok(':') | tok(';') | tok('<') |
               tok('=') | tok('>') | tok('?') | tok('@') | tok('A') | tok('B') | tok('C') |
               tok('D') | tok('E') | tok('F') | tok('G') | tok('H') | tok('I') | tok('J') |
               tok('K') | tok('L') | tok('M') | tok('N') | tok('O') | tok('P') | tok('Q') |
               tok('R') | tok('S') | tok('T') | tok('U') | tok('V') | tok('W') | tok('X') |
               tok('Y') | tok('Z') | tok('[') | tok('\\') | tok(']') | tok('^') | tok('_') |
               tok('`');
    };
    RULE(start, std::vector<char>) { return +ops >> eof; };
    RULE(long_seq)
    {
        return ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> tok('y');
    };
    static constexpr std::size_t seq_len = 40;
    PEG_START(start);
};

struct EmptyTypedActions
{};

TEST_CASE("action: an operator table of 64 branches reduces via transparent branches")
{
    static_assert(decltype(LongAlt::ops_body())::arity == 64);
    std::string table;
    for (int c = 33; c <= 96; ++c) {
        table.push_back(static_cast<char>(c));
    }
    for (const char c : table) {
        std::string one(1, c);
        peg::Context ctx{one};
        CHECK(LongAlt::recognize(LongAlt::ops, ctx));
        CHECK(ctx.ended());
    }
    const std::string in = table + table;
    peg::Context ctx{in};
    EmptyTypedActions ea;
    auto v = LongAlt::parse(ctx, ea);
    REQUIRE(v.has_value());
    CHECK(std::string(v->begin(), v->end()) == in);
    CHECK(ctx.ended());
    CHECK(LongAlt::to_dot().find("\"ops\"") != std::string::npos);
}

TEST_CASE("action: a sequence of 40 children")
{
    static_assert(decltype(LongAlt::long_seq_body())::arity == LongAlt::seq_len);
    const std::string in = std::string(LongAlt::seq_len - 1, 'x') + 'y';
    peg::Context ctx{in};
    EmptyTypedActions ea;
    auto v = LongAlt::parse(LongAlt::long_seq, ctx, ea);
    REQUIRE(v.has_value());
    CHECK(*v == 'y');
    CHECK(ctx.ended());
    const std::string short_in = in.substr(1);
    peg::Context sctx{short_in};
    CHECK_FALSE(LongAlt::recognize(LongAlt::long_seq, sctx));
}

namespace
{

struct PEG_GRAMMAR(Pairs)
{
    RULE(number, int) { return +tok(digit); };
    RULE(pair, std::pair<int, int>) { return number >> ch(',') >> number >> eof; };
    PEG_START(pair);
};

struct PairTyped
{
    peg::Context<char>* input;
    struct NumR
    {
        using result_type = int;
        peg::Context<char>* input;
        int operator()(peg::Span, const std::vector<char>& digits) const
        {
            int n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct PairR
    {
        using result_type = std::pair<int, int>;
        std::pair<int, int> operator()(peg::Span, int first, int second) const
        {
            return {first, second};
        }
    };
    NumR reducer(Pairs::number_tag) { return {input}; }
    PairR reducer(Pairs::pair_tag) { return {}; }
};

} // namespace

TEST_CASE("RULE declared type may contain commas")
{
    using Ctx = peg::Context<char>;
    std::string s = "3,4";
    Ctx ctx{s};
    PairTyped actions{&ctx};
    static_assert(
        std::is_same_v<decltype(Pairs::parse(ctx, actions)), std::optional<std::pair<int, int>>>);
    auto v = Pairs::parse(ctx, actions);
    REQUIRE(v.has_value());
    CHECK(v->first == 3);
    CHECK(v->second == 4);
    CHECK(ctx.ended());
}
