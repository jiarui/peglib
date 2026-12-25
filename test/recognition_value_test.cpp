// R2 fixed value_type SemanticActions reduction, ReductionArena, chain and
// custom cursor hook tests.
#include "doctest.h"

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <peglib/context.h>
#include <peglib/parse.h>

namespace
{

using CharCtx = peg::Context<char, void, peg::diag_none>;
using peg::BodyItem;
using peg::BodyItemKind;
using peg::EntryView;

static_assert(
    std::is_same_v<decltype(std::declval<peg::ActionContext&>().input<CharCtx>()), CharCtx&>);
static_assert(std::is_same_v<decltype(std::declval<const peg::ActionContext&>().input<CharCtx>()),
                             const CharCtx&>);

// ---------------------------------------------------------------------------
// Direct ReductionArena contract (marks, reverse destruction, non-copyable).
// ---------------------------------------------------------------------------

struct PtrLog
{
    std::unique_ptr<int> p;
    static std::vector<int> destroyed;

    explicit PtrLog(int v) : p{std::make_unique<int>(v)} {}
    PtrLog(const PtrLog&) = delete;
    PtrLog& operator=(const PtrLog&) = delete;
    PtrLog(PtrLog&&) noexcept = default;
    PtrLog& operator=(PtrLog&&) noexcept = default;
    ~PtrLog()
    {
        if (p) {
            destroyed.push_back(*p);
        }
    }
};

std::vector<int> PtrLog::destroyed;

TEST_CASE("recognition R2: ReductionArena LIFO pop_to and marks")
{
    static_assert(!std::is_copy_constructible_v<peg::ReductionArena<int>>);
    PtrLog::destroyed.clear();
    {
        peg::ReductionArena<PtrLog> arena;
        CHECK(arena.empty());
        arena.push(PtrLog{10});
        arena.push(PtrLog{20});
        arena.push(PtrLog{30});
        CHECK(arena.size() == 3u);
        arena.pop_to(1); // removes 30 then 20
        CHECK(arena.size() == 1u);
        arena.push(PtrLog{40});
        arena.pop_to(1); // removes 40
        arena.push(PtrLog{50});
        arena.clear();
        CHECK(arena.empty());
    }
    CHECK(PtrLog::destroyed == std::vector<int>{30, 20, 40, 50, 10});
}

// ---------------------------------------------------------------------------
// Full fixed value_type Actions with hooks and ordered hook log.
// ---------------------------------------------------------------------------

struct ValG : peg::grammar<ValG>
{
    RULE(num) { return +tok(digit); };
    RULE(two) { return num >> ch(' ') >> num; };
    RULE(one_seq) { return ch('(') >> num >> ch(')'); };
    RULE(opt_test) { return num >> -(ch(':') >> num) >> ch(';'); };
    RULE(star_group) { return *(num >> ch(':') >> num); };
    RULE(sep_r) { return num >> *(ch(',') >> num); };
    RULE(wrap_sep) { return ch('[') >> commit(num >> *(ch(',') >> num)) >> ch(']'); };
    RULE(void_alt) { return (ch('x') | ch('y')) >> num; };
    RULE(void_star) { return *ch('z'); };
    PEG_START(two);
};

struct FullValueActions
{
    using value_type = long long;
    std::vector<std::string>* events = nullptr;

    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        const std::string text = actx.slice(sp);
        if (events) {
            events->push_back("leaf:" + text);
        }
        return text.empty() ? 0 : (text[0] - '0');
    }

    long long make_list(peg::ActionContext&, peg::ArgRange<long long> r)
    {
        long long sum = 0;
        for (long long v : r) {
            sum += v;
        }
        if (events) {
            events->push_back("list(" + std::to_string(r.size()) + ")=" + std::to_string(sum));
        }
        return sum + 1000 * static_cast<long long>(r.size());
    }

    long long make_optional(peg::ActionContext&, long long v, bool present)
    {
        if (events) {
            events->push_back(std::string("opt:") + (present ? "1" : "0"));
        }
        return present ? v * 10 : -7;
    }

    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView view, peg::ArgRange<long long> args)
    {
        long long sum = 0;
        for (long long v : args) {
            sum += v;
        }
        if (events) {
            events->push_back("reduce(" + std::to_string(args.size()) +
                              ") span=" + std::to_string(view.span().start) + "," +
                              std::to_string(view.span().end));
        }
        if constexpr (std::is_same_v<Tag, ValG::num_tag>) {
            return sum; // single value from star (or sum from make_list)
        } else if constexpr (std::is_same_v<Tag, ValG::two_tag>) {
            return args.size() == 2 ? args[0] * 10 + args[1] : -1;
        } else if constexpr (std::is_same_v<Tag, ValG::one_seq_tag>) {
            return args.size() == 1 ? args[0] + 500 : -2;
        } else if constexpr (std::is_same_v<Tag, ValG::opt_test_tag>) {
            return args.size() == 2 ? args[0] * 100 + args[1] : -3;
        } else if constexpr (std::is_same_v<Tag, ValG::sep_r_tag>) {
            // Rule-level separated list: flat item values, no make_list wrapper.
            return sum + 100000 * static_cast<long long>(args.size());
        } else {
            return sum;
        }
    }
};

TEST_CASE("recognition R2: fixed value_type hook ArgRange shapes and list/optional hooks")
{
    {
        std::string src = "3 4";
        CharCtx ctx{src};
        FullValueActions act;
        auto v = ValG::parse(ctx, act);
        REQUIRE(v.has_value());
        // num("3"): star of 1 leaf -> leaf(3), make_list(size 1 -> 3 + 1000 = 1003), num reduce sum
        // = 1003. two: args [1003, 1004] -> 1003*10 + 1004 = 11034.
        CHECK(*v == 11034);
    }
    {
        std::string src = "(7)";
        CharCtx ctx{src};
        FullValueActions act;
        auto v = ValG::parse(ValG::one_seq, ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 1507); // num=1007, one_seq adds 500
        ctx.reset(0);
        auto p = ValG::parse(ValG::one_seq, ctx);
        REQUIRE(static_cast<bool>(p));
        CHECK(p.reduce(act) == *v);
    }
    {
        std::string src = "5:6;";
        CharCtx ctx{src};
        std::vector<std::string> events;
        FullValueActions act{&events};
        auto v = ValG::parse(ValG::opt_test, ctx, act);
        REQUIRE(v.has_value());
        // opt_test: num("5")=1007, num("6")=1006? make_optional present -> *10.
        CHECK(*v > 0);
        bool saw_opt1 = false;
        for (const auto& e : events) {
            if (e == "opt:1") {
                saw_opt1 = true;
            }
        }
        CHECK(saw_opt1);
    }
    {
        std::string src = "1:2,3:4";
        CharCtx ctx{src};
        // star_group on "1:2" (partial): groups contain two child values -> make_list per group ->
        // outer make_list
        FullValueActions act;
        auto v = ValG::parse(ValG::star_group, ctx, act);
        REQUIRE(v.has_value());
        CHECK(ctx.mark() == 3u); // stops before ','
    }
    {
        std::string src = "4,5,6";
        CharCtx ctx{src};
        std::vector<std::string> events;
        FullValueActions act{&events};
        auto v = ValG::parse(ValG::sep_r, ctx, act);
        REQUIRE(v.has_value());
        // Items: each single digit num -> make_list(1) -> values (4+1000)=1004, (5+1000)=1005,
        // (6+1000)=1006. sep_r rule gets flat 3 args -> sum = 3015 + 100000*3 = 33015.
        CHECK(*v == 3015 + 300000);
        bool saw_list3 = false;
        for (const auto& e : events) {
            if (e.rfind("list(3)=", 0) == 0) {
                saw_list3 = true;
            }
        }
        CHECK_FALSE(saw_list3); // rule-level separated list never wraps args in make_list(3)

        // Nested separated list inside seq DOES wrap via make_list at expression level.
        std::string src2 = "[4,5]";
        CharCtx ctx2{src2};
        events.clear();
        auto v2 = ValG::parse(ValG::wrap_sep, ctx2, act);
        REQUIRE(v2.has_value());
        bool saw_wrap_list2 = false;
        for (const auto& e : events) {
            if (e.rfind("list(2)=", 0) == 0) {
                saw_wrap_list2 = true;
            }
        }
        CHECK(saw_wrap_list2);
    }
    {
        std::string src = "x8";
        CharCtx ctx{src};
        FullValueActions act;
        auto v = ValG::parse(ValG::void_alt, ctx, act);
        REQUIRE(
            v.has_value()); // void alt choice header consumed; rule arg count handled without throw
    }
    {
        std::string src = "zzz";
        CharCtx ctx{src};
        // star of void ch: repetition header with empty inner range; rule reduce still called (0
        // args).
        FullValueActions act;
        auto v = ValG::parse(ValG::void_star, ctx, act);
        REQUIRE(v.has_value()); // void_star rule reduce template returns sum=0 with 0 args ->
                                // has_value true
        CHECK(*v == 0);
    }
}

// Correct one_seq expected value check (compute independent oracle):
TEST_CASE("recognition R2: one_seq value equals exact leaf and list hooks")
{
    // num on "7": body is +tok(digit) -> star of tok leaf -> reduce_value<star> calls leaf -> 7,
    // make_list([7]) returns 7 + 1000*1 = 1007; num reduce with 1 arg returns sum = 1007.
    // one_seq body ch('(') >> num >> ch(')') has 1 producing child -> args=[1007] -> 1007+500 =
    // 1507.
    std::string src = "(7)";
    CharCtx ctx{src};
    FullValueActions act;
    auto v = ValG::parse(ValG::one_seq, ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 1507);
}

// Absence of optional hooks falls back cleanly; rule reduce absent falls back to arg0 or V{}.
struct MinimalValueActions
{
    using value_type = int;
    template<class Tag>
    int reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<int>)
    {
        return 0;
    }
};

struct NoHooksValueActions
{
    using value_type = int; // no reduce, no leaf, no list, no optional, no enter, no chain
};

struct OnlyOptNoList
{
    using value_type = int;
    template<class Tag>
    int reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<int> r)
    {
        int s = 0;
        for (int v : r) {
            s += v;
        }
        return s;
    }
};

TEST_CASE("recognition R2: optional hook fallbacks and no-hook Actions")
{
    std::string src = "(7)";
    CharCtx ctx{src};
    MinimalValueActions min_act;
    auto v = ValG::parse(ValG::one_seq, ctx, min_act);
    REQUIRE(v.has_value());
    // num star make_list missing -> V{}=0 -> num reduce -> 0 -> one_seq args=[0] -> reduce returns
    // 0.
    CHECK(*v == 0);

    std::string src2 = "x8";
    CharCtx ctx2{src2};
    NoHooksValueActions none_act;
    auto v2 = ValG::parse(ValG::void_alt, ctx2, none_act);
    REQUIRE(v2.has_value());
    CHECK(*v2 == 0);

    // make_optional absent on producing inner returns inner (fallback present ? inner : V{}).
    OnlyOptNoList opt_fb;
    std::string src3 = "5:6;";
    CharCtx ctx3{src3};
    auto v3 = ValG::parse(ValG::opt_test, ctx3, opt_fb);
    REQUIRE(v3.has_value());
    CHECK(*v3 >= 0);
}

// ---------------------------------------------------------------------------
// Custom cursor hooks on specific tags only (other tags use default reduce).
// ---------------------------------------------------------------------------

struct CustomG : peg::grammar<CustomG>
{
    static constexpr auto opt_branch() { return -(ch('-') >> num); };
    RULE(num) { return +tok(digit); };
    RULE(pair_c) { return num >> ch(',') >> num; };
    RULE(tree_c) { return (num >> opt_branch()) >> *(num); };
    RULE(alt_c) { return ch('a') | ch('b'); };
    PEG_START(pair_c);
};

struct CustomFixed
{
    using value_type = long long;
    int mode =
        0; // 0 = normal; 1 = leave cursor unconsumed; 2 = wrong child tag; 3 = non-child item

    template<class E>
    long long leaf(peg::ActionContext&, peg::Span)
    {
        return 1;
    }

    long long make_list(peg::ActionContext&, peg::ArgRange<long long> r)
    {
        long long s = 0;
        for (long long v : r) {
            s += v;
        }
        return s;
    }

    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> r)
    {
        if constexpr (std::is_same_v<Tag, CustomG::num_tag>) {
            return r.empty() ? 0 : r[0];
        } else {
            long long s = 0;
            for (long long v : r) {
                s += v * 10;
            }
            return s + static_cast<long long>(r.size());
        }
    }

    template<class Tag>
        requires std::is_same_v<Tag, CustomG::pair_c_tag> ||
                 std::is_same_v<Tag, CustomG::tree_c_tag>
    long long reduce_custom(peg::ActionContext&, peg::EntryCursor& cursor, peg::EntryView)
    {
        if constexpr (std::is_same_v<Tag, CustomG::pair_c_tag>) {
            if (mode == 1) {
                return 111; // intentionally does not consume cursor -> reducer throws logic_error
            }
            if (mode == 2) {
                return peg::reduce_cursor_child<CustomG, CustomG::alt_c_tag, CharCtx, CustomFixed>(
                    cursor);
            }
            const long long a =
                peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, CustomFixed>(cursor);
            const long long b =
                peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, CustomFixed>(cursor);
            return a * 100 + b;
        } else {
            // Advance past first child onto the optional header (non-child item) -> helper throws.
            cursor.next();
            (void)peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, CustomFixed>(cursor);
            return 0;
        }
    }
};

struct DigitCustom
{
    using value_type = long long;
    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        const std::string s = actx.slice(sp);
        return s.empty() ? 0 : s[0] - '0';
    }
    long long make_list(peg::ActionContext&, peg::ArgRange<long long> r)
    {
        long long s = 0;
        for (long long v : r) {
            s += v;
        }
        return s;
    }
    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> r)
    {
        long long s = 0;
        for (long long v : r) {
            s += v;
        }
        return s;
    }
    template<class Tag>
        requires std::is_same_v<Tag, CustomG::pair_c_tag>
    long long reduce_custom(peg::ActionContext&, peg::EntryCursor& cursor, peg::EntryView)
    {
        const long long a =
            peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, DigitCustom>(cursor);
        const long long b =
            peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, DigitCustom>(cursor);
        return a * 100 + b;
    }
};

struct TreeActions
{
    using value_type = long long;
    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        return actx.slice(sp)[0] - '0';
    }
    long long make_list(peg::ActionContext&, peg::ArgRange<long long> r)
    {
        long long s = 0;
        for (long long v : r) {
            s += v;
        }
        return s;
    }
    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> r)
    {
        long long s = 0;
        for (long long v : r) {
            s += v;
        }
        return s;
    }
    template<class Tag>
        requires std::is_same_v<Tag, CustomG::tree_c_tag>
    long long reduce_custom(peg::ActionContext&, peg::EntryCursor& cursor, peg::EntryView)
    {
        EntryView child_view = cursor.child();
        long long first = peg::reduce_entry_value<CustomG, CustomG::num_tag, CharCtx, TreeActions>(
            cursor, child_view);
        cursor.enter(child_view);
        const std::size_t nested_depth = cursor.depth();
        cursor.leave();
        if (nested_depth != 2u) {
            throw std::logic_error{"bad nested depth"};
        }
        cursor.next(); // now past child item in parent frame
        long long acc = first;
        while (!cursor.at_end()) {
            const BodyItem it = cursor.item();
            if (it.kind() == BodyItemKind::optional) {
                const std::size_t end = it.range_end();
                cursor.next();
                if (it.count() != 0) {
                    acc +=
                        peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, TreeActions>(
                            cursor) *
                        100;
                }
                cursor.advance_to(end);
            } else if (it.kind() == BodyItemKind::repetition) {
                const std::size_t end = it.range_end();
                const std::uint32_t count = it.count();
                cursor.next();
                for (std::uint32_t i = 0; i < count; ++i) {
                    cursor.next(); // group header
                    acc +=
                        peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, TreeActions>(
                            cursor) *
                        10;
                }
                cursor.advance_to(end);
            } else {
                cursor.next();
            }
        }
        return acc;
    }
};

TEST_CASE("recognition R2: reduce_custom cursor helpers and cursor contract errors")
{
    {
        std::string src = "3,4";
        CharCtx ctx{src};
        CustomFixed act;
        auto v = CustomG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 101); // num via leaf hook = 1 each -> 1*100 + 1 = 101
    }
    {
        DigitCustom dc;
        std::string src = "8,9";
        CharCtx ctx{src};
        auto v = CustomG::parse(ctx, dc);
        REQUIRE(v.has_value());
        CHECK(*v == 809);
    }
    {
        TreeActions ta;
        std::string clean = "3-4";
        CharCtx cctx{clean};
        auto v = CustomG::parse(CustomG::tree_c, cctx, ta);
        REQUIRE(v.has_value());
        CHECK(*v == 403);
    }
    {
        // Error branches: unconsumed cursor, wrong tag, detached cursor context.
        std::string src = "1,2";
        CharCtx ctx{src};
        CustomFixed c1;
        c1.mode = 1;
        CHECK_THROWS_AS((void)CustomG::parse(ctx, c1), std::logic_error);

        ctx.reset(0);
        CustomFixed c2;
        c2.mode = 2;
        CHECK_THROWS_AS((void)CustomG::parse(ctx, c2), std::logic_error);

        ctx.reset(0);
        CustomFixed c3;
        c3.mode = 3;
        CHECK_THROWS_AS((void)CustomG::parse(CustomG::tree_c, ctx, c3), std::logic_error);

        ctx.reset(0);
        auto parsed = CustomG::parse(ctx);
        REQUIRE(static_cast<bool>(parsed));
        EntryView root_view = parsed.root();
        peg::EntryCursor detached{root_view};
        // Find first child item inside body by entering past control headers:
        std::size_t steps = 0;
        while (!detached.at_end() && detached.item().kind() != BodyItemKind::child && steps < 32) {
            detached.next();
            ++steps;
        }
        if (!detached.at_end() && detached.item().kind() == BodyItemKind::child) {
            auto call_child = [&]() -> long long {
                return peg::reduce_cursor_child<CustomG, CustomG::num_tag, CharCtx, CustomFixed>(
                    detached);
            };
            auto call_entry = [&]() -> long long {
                return peg::reduce_entry_value<CustomG, CustomG::num_tag, CharCtx, CustomFixed>(
                    detached, detached.child());
            };
            CHECK_THROWS_AS(call_child(), std::logic_error);
            CHECK_THROWS_AS(call_entry(), std::logic_error);
            CHECK_THROWS_AS(detached.advance_to(100000), std::out_of_range);
        }
        peg::EntryCursor nested{root_view};
        nested.enter(root_view);
        CHECK(nested.depth() == 2u);
    }
}

// ---------------------------------------------------------------------------
// Operator chain hooks (left levels, multi-op Ops, right-assoc level).
// ---------------------------------------------------------------------------

struct CToken
{
    int id = 0;
    int val = 0;
};
using TokCtx = peg::Context<CToken, void, peg::diag_none>;

struct ChainG : peg::grammar<ChainG>
{
    static constexpr auto tk(int id) { return peg::tok(peg::tok_is<CToken, int>{id}); }
    RULE(base) { return tk(1); };
    RULE(mul_l) { return base >> *((tk(2) | tk(3)) >> base); };
    RULE(add_l) { return mul_l >> *((tk(4) | tk(5)) >> mul_l); };
    RULE(rpow) { return base >> -(tk(6) >> rpow); };
    PEG_START(add_l);
};

static_assert(peg::detail::rec::rec_chain_v<ChainG, ChainG::add_l_tag>);
static_assert(peg::detail::rec::rec_chain_v<ChainG, ChainG::rpow_tag>);

std::vector<CToken> make_chain_tokens(const std::string& text)
{
    std::vector<CToken> out;
    for (char c : text) {
        if (c >= '1' && c <= '9') {
            out.push_back(CToken{1, c - '0'});
        } else if (c == '*') {
            out.push_back(CToken{2, 0});
        } else if (c == '/') {
            out.push_back(CToken{3, 0});
        } else if (c == '+') {
            out.push_back(CToken{4, 0});
        } else if (c == '-') {
            out.push_back(CToken{5, 0});
        } else if (c == '^') {
            out.push_back(CToken{6, 0});
        }
    }
    return out;
}

template<class Tag>
const char* chain_level_name()
{
    if constexpr (std::is_same_v<Tag, ChainG::add_l_tag>) {
        return "add";
    } else if constexpr (std::is_same_v<Tag, ChainG::mul_l_tag>) {
        return "mul";
    } else if constexpr (std::is_same_v<Tag, ChainG::rpow_tag>) {
        return "rpow";
    } else {
        return "base";
    }
}

struct ChainFixedActions
{
    using value_type = long long;
    std::vector<std::string>* log;
    bool step_without_rhs_tok = false; // handled by separate type below; keep false

    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        const CToken& t = actx.input<TokCtx>().at(sp.start);
        const long long v = t.id == 1 ? t.val : t.id;
        log->push_back("L:" + std::to_string(v));
        return v;
    }

    template<class Tag>
    void enter(peg::ActionContext&, peg::EntryView)
    {
        log->push_back(std::string("E:") + chain_level_name<Tag>());
    }

    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> args)
    {
        log->push_back(std::string("R:") + chain_level_name<Tag>());
        return args.empty() ? 0 : args[0];
    }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {
        log->push_back(std::string("B:") + chain_level_name<LevelTag>());
    }

    template<class LevelTag>
    long long chain_pre_rhs(peg::ActionContext&, long long acc, const long long&)
    {
        log->push_back(std::string("P:") + chain_level_name<LevelTag>());
        return acc;
    }

    template<class LevelTag>
    long long
    chain_step(peg::ActionContext&, std::size_t rhs_tok, long long acc, long long op, long long rhs)
    {
        log->push_back(std::string("S:") + chain_level_name<LevelTag>() + "@" +
                       std::to_string(rhs_tok) + " op=" + std::to_string(op));
        if constexpr (std::is_same_v<LevelTag, ChainG::mul_l_tag>) {
            return acc * rhs;
        } else if constexpr (std::is_same_v<LevelTag, ChainG::add_l_tag>) {
            return op == 4 ? acc + rhs : acc - rhs;
        } else {
            return acc * 10 + rhs; // right-assoc: distinguishes associativity from left fold
        }
    }

    template<class LevelTag>
    long long chain_finish(peg::ActionContext&, long long acc)
    {
        log->push_back(std::string("F:") + chain_level_name<LevelTag>());
        return acc;
    }
};

TEST_CASE("recognition R2: chain hooks order, rhs_tok, op value and associativity")
{
    std::vector<CToken> tokens = make_chain_tokens("1+2*3");
    TokCtx ctx{tokens};
    std::vector<std::string> log;
    ChainFixedActions act{&log};
    auto v = ChainG::parse(ctx, act);
    REQUIRE(v.has_value());
    CHECK(*v == 7);
    const std::vector<std::string> expected{
        "E:add", "B:add",  "B:mul",        "E:base", "L:1",          "R:base", "F:mul", "L:4",
        "P:add", "B:mul",  "E:base",       "L:2",    "R:base",       "L:2",    "P:mul", "E:base",
        "L:3",   "R:base", "S:mul@4 op=2", "F:mul",  "S:add@2 op=4", "F:add",  "R:add"};
    CHECK(log == expected);

    // Standalone chain level rule entry runs its own enter/reduce wrapper once.
    log.clear();
    ctx.reset(0);
    std::vector<CToken> t2 = make_chain_tokens("2*3*4");
    TokCtx ctx2{t2};
    auto v2 = ChainG::parse(ChainG::mul_l, ctx2, act);
    REQUIRE(v2.has_value());
    CHECK(*v2 == 24);
    CHECK(log.back() == "R:mul");

    // Right-associative chain: 1 ^ 2 ^ 3 folds as 1 step (2 step 3) -> inner 23, outer 33.
    std::vector<CToken> t3 = make_chain_tokens("1^2^3");
    TokCtx ctx3{t3};
    auto v3 = ChainG::parse(ChainG::rpow, ctx3, act);
    REQUIRE(v3.has_value());
    CHECK(*v3 == 33);

    // Same chain rule on sealed table gives same result.
    ctx.reset(0);
    auto parsed = ChainG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    std::vector<std::string> log2;
    ChainFixedActions act2{&log2};
    CHECK(parsed.reduce(act2) == 7);
}

struct Step3Actions
{
    using value_type = long long;
    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        const CToken& t = actx.input<TokCtx>().at(sp.start);
        return t.id == 1 ? t.val : t.id;
    }
    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> a)
    {
        return a.empty() ? 0 : a[0];
    }
    template<class LevelTag>
    long long chain_step(peg::ActionContext&, long long acc, long long op, long long rhs)
    {
        (void)op;
        if constexpr (std::is_same_v<LevelTag, ChainG::mul_l_tag>) {
            return acc * rhs;
        } else {
            return acc + rhs;
        }
    }
};

struct PlainFixed
{
    using value_type = long long;
    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        const CToken& t = actx.input<TokCtx>().at(sp.start);
        return t.id == 1 ? t.val : t.id;
    }
    long long make_list(peg::ActionContext&, peg::ArgRange<long long> r)
    {
        long long s = 0;
        for (long long x : r) {
            s += x;
        }
        return s + 1000;
    }
    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> a)
    {
        if constexpr (std::is_same_v<Tag, ChainG::base_tag>) {
            return a.empty() ? -5 : a[0];
        } else {
            return static_cast<long long>(a.size()) * 100 + (a.size() > 0 ? a[0] : 0);
        }
    }
};

struct SelectiveReduceChain
{
    using value_type = long long;
    template<class E>
    long long leaf(peg::ActionContext& actx, peg::Span sp)
    {
        return actx.input<TokCtx>().at(sp.start).val;
    }
    template<class Tag>
        requires std::is_same_v<Tag, ChainG::base_tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> a)
    {
        return a.empty() ? 0 : a[0];
    }
    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {}
    template<class LevelTag>
    long long chain_step(peg::ActionContext&, long long acc, long long, long long rhs)
    {
        if constexpr (std::is_same_v<LevelTag, ChainG::mul_l_tag>) {
            return acc * rhs;
        } else {
            return acc + rhs;
        }
    }
};

TEST_CASE("recognition R2: chain fallback without chain hooks and without chain reduce")
{
    Step3Actions s3;
    std::vector<CToken> tokens = make_chain_tokens("1+2*3+4");
    TokCtx ctx{tokens};
    static_assert(peg::has_chain_step_v<Step3Actions, ChainG::add_l_tag>);
    static_assert(!peg::has_chain_step_rhs_tok_v<Step3Actions, ChainG::add_l_tag>);
    auto v = ChainG::parse(ctx, s3);
    REQUIRE(v.has_value());
    CHECK(*v == 11); // 1 + 2*3 + 4 = 11

    PlainFixed plain;
    static_assert(!peg::has_chain_begin_v<PlainFixed, ChainG::add_l_tag>);
    std::vector<CToken> t2 = make_chain_tokens("2+3");
    TokCtx ctx2{t2};
    auto vp = ChainG::parse(ctx2, plain);
    REQUIRE(vp.has_value());
    CHECK(*vp == 402);

    SelectiveReduceChain sel;
    std::vector<CToken> t3 = make_chain_tokens("2+3*4");
    TokCtx ctx3{t3};
    auto vs = ChainG::parse(ctx3, sel);
    REQUIRE(vs.has_value());
    CHECK(*vs == 14); // chain hooks fold 2 + 3*4 = 14 without needing reduce<add_l>
}

// ---------------------------------------------------------------------------
// Move-only value_type with arena reallocation across nested children.
// ---------------------------------------------------------------------------

struct MoveVal
{
    static int alive;
    std::unique_ptr<long long> p;

    MoveVal() : p{std::make_unique<long long>(0)} { ++alive; }
    explicit MoveVal(long long v) : p{std::make_unique<long long>(v)} { ++alive; }
    MoveVal(const MoveVal&) = delete;
    MoveVal& operator=(const MoveVal&) = delete;
    MoveVal(MoveVal&& other) noexcept : p{std::move(other.p)} { ++alive; }
    MoveVal& operator=(MoveVal&& other) noexcept
    {
        p = std::move(other.p);
        return *this;
    }
    ~MoveVal() { --alive; }
};

int MoveVal::alive = 0;

struct WideG : peg::grammar<WideG>
{
    RULE(r0) { return tok(digit); };
    RULE(r1) { return tok(digit); };
    RULE(r2) { return tok(digit); };
    RULE(r3) { return tok(digit); };
    RULE(r4) { return tok(digit); };
    RULE(r5) { return tok(digit); };
    RULE(r6) { return tok(digit); };
    RULE(r7) { return tok(digit); };
    RULE(wide) { return r0 >> r1 >> r2 >> r3 >> r4 >> r5 >> r6 >> r7; };
    PEG_START(wide);
};

struct MoveActions
{
    using value_type = MoveVal;
    int throw_on_rule = -1; // 7 -> throw at r7 reduce

    template<class E>
    MoveVal leaf(peg::ActionContext& actx, peg::Span sp)
    {
        const std::string s = actx.slice(sp);
        return MoveVal{s.empty() ? 0 : (s[0] - '0')};
    }

    MoveVal make_list(peg::ActionContext&, peg::ArgRange<MoveVal> r)
    {
        long long sum = 0;
        for (const auto& v : r) {
            sum += *v.p;
        }
        return MoveVal{sum};
    }

    template<class Tag>
    MoveVal reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<MoveVal> args)
    {
        if constexpr (std::is_same_v<Tag, WideG::r7_tag>) {
            if (throw_on_rule == 7) {
                throw 42; // int exception propagates unchanged
            }
        }
        long long sum = 0;
        for (const auto& v : args) {
            sum += *v.p;
        }
        if constexpr (std::is_same_v<Tag, WideG::wide_tag>) {
            // wide has 8 rule children args; verify all 8 arrived in order.
            return MoveVal{sum * 100 + static_cast<long long>(args.size())};
        } else {
            return MoveVal{sum * 10 + 1}; // encode child origin in tens digit
        }
    }
};

TEST_CASE("recognition R2: move-only value_type arena reallocation and exception unwind")
{
    std::string src = "12345678";
    CharCtx ctx{src};
    MoveActions act;
    CHECK(MoveVal::alive == 0);
    {
        auto v = WideG::parse(ctx, act);
        REQUIRE(v.has_value());
        // Each ri: 1 leaf digit d -> make_list sum=d -> ri reduce = d*10+1 (d=1..8).
        // wide sum = sum_{d=1..8}(10d+1) = 10*36 + 8 = 368 -> *100 + 8 = 36808.
        CHECK(*v->p == 36808);
        CHECK(MoveVal::alive == 1); // only returned value alive
    }
    CHECK(MoveVal::alive == 0);

    // Exception during r7 reduce unwinds arena values pushed by earlier children in order.
    ctx.reset(0);
    auto parsed = WideG::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    MoveActions throwing;
    throwing.throw_on_rule = 7;
    CHECK_THROWS_AS((void)parsed.reduce(throwing), int);
    CHECK(MoveVal::alive == 0);

    ctx.reset(0);
    MoveActions throwing2;
    throwing2.throw_on_rule = 7;
    CHECK_THROWS_AS((void)WideG::parse(ctx, throwing2), int);
    CHECK(MoveVal::alive == 0);

    // Same sealed table still reduces cleanly afterwards.
    ctx.reset(0);
    auto parsed2 = WideG::parse(ctx);
    MoveVal v2 = parsed2.reduce(act);
    CHECK(*v2.p == 36808);
}

struct NestCustomG : peg::grammar<NestCustomG>
{
    RULE(num) { return +tok(digit); };
    RULE(pair) { return num >> -(ch(',') >> pair); };
    RULE(nop) { return ch('x'); };
    PEG_START(pair);
};

struct NestCustomActions
{
    using value_type = int;
    int num_calls = 0;
    int pair_calls = 0;

    template<class E>
    int leaf(peg::ActionContext&, peg::Span)
    {
        return 1;
    }

    int make_list(peg::ActionContext&, peg::ArgRange<int> r)
    {
        int s = 0;
        for (int v : r) {
            s += v;
        }
        return s;
    }

    template<class Tag>
    int reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<int> r)
    {
        int s = 0;
        for (int v : r) {
            s += v;
        }
        return s;
    }

    template<class Tag>
        requires std::is_same_v<Tag, NestCustomG::num_tag> ||
                 std::is_same_v<Tag, NestCustomG::pair_tag>
    int reduce_custom(peg::ActionContext&, peg::EntryCursor& cur, peg::EntryView)
    {
        if constexpr (std::is_same_v<Tag, NestCustomG::num_tag>) {
            ++num_calls;
            int n = 0;
            while (!cur.at_end()) {
                cur.next();
                ++n;
            }
            return n > 0 ? 10 : 0;
        } else {
            ++pair_calls;
            CHECK(cur.depth() == 1u);
            if (!cur.at_end() && cur.item().kind() == BodyItemKind::child) {
                EntryView child_view = cur.child();
                cur.enter(child_view);
                CHECK(cur.depth() == 2u);
                cur.leave();
                CHECK(cur.depth() == 1u);
            }
            int acc = 0;
            while (!cur.at_end()) {
                const BodyItem it = cur.item();
                if (it.kind() == BodyItemKind::child) {
                    CHECK(cur.child().rule() ==
                          peg::grammar_rule_id<NestCustomG, NestCustomG::num_tag>());
                    acc += peg::reduce_cursor_child<NestCustomG,
                                                    NestCustomG::num_tag,
                                                    CharCtx,
                                                    NestCustomActions>(cur);
                    CHECK(cur.depth() == 1u);
                } else if (it.kind() == BodyItemKind::optional) {
                    const std::size_t end = it.range_end();
                    cur.next();
                    if (it.count() != 0) {
                        acc += peg::reduce_cursor_child<NestCustomG,
                                                        NestCustomG::pair_tag,
                                                        CharCtx,
                                                        NestCustomActions>(cur);
                        CHECK(cur.depth() == 1u);
                    }
                    cur.advance_to(end);
                } else {
                    cur.next();
                }
            }
            return acc + 1;
        }
    }
};

TEST_CASE("recognition: nested reduce_custom reuses cursor stack and preserves outer frames")
{
    {
        std::string src = "1,2,3,4";
        CharCtx ctx{src};
        NestCustomActions act;
        auto v = NestCustomG::parse(ctx, act);
        REQUIRE(v.has_value());
        CHECK(*v == 44);
        CHECK(act.num_calls == 4);
        CHECK(act.pair_calls == 4);
    }
    {
        // Multiple reduce() calls on one sealed ParseResult plus repeated shortcut runs.
        std::string src = "1,2,3";
        CharCtx ctx{src};
        auto parsed = NestCustomG::parse(ctx);
        REQUIRE(static_cast<bool>(parsed));
        NestCustomActions a1;
        NestCustomActions a2;
        CHECK(parsed.reduce(a1) == 33);
        CHECK(parsed.reduce(a2) == 33);
        CHECK(a1.num_calls == 3);
        CHECK(a1.pair_calls == 3);
        CHECK(a2.num_calls == 3);
        CHECK(a2.pair_calls == 3);

        ctx.reset(0);
        NestCustomActions a3;
        auto v3 = NestCustomG::parse(ctx, a3);
        REQUIRE(v3.has_value());
        CHECK(*v3 == 33);
    }
    {
        // advance_to(0) on a matched rule with empty body (nullptr data) is valid.
        std::string src = "x";
        CharCtx ctx{src};
        auto parsed = NestCustomG::parse(NestCustomG::nop, ctx);
        REQUIRE(static_cast<bool>(parsed));
        CHECK(parsed.root().body().data() == nullptr);
        peg::EntryCursor cur{parsed.root()};
        cur.advance_to(0);
        CHECK(cur.at_end());
        CHECK(cur.index() == 0u);
        CHECK_THROWS_AS(cur.advance_to(1), std::out_of_range);
    }
}

} // namespace
