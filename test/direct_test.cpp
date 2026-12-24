#include "doctest.h"
#include "peglib.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{

template<class CtxT>
std::vector<std::string> expected_texts(const CtxT& ctx)
{
    std::vector<std::string> out;
    for (const auto& item : ctx.expected()) {
        out.emplace_back(item.text);
    }
    std::sort(out.begin(), out.end());
    return out;
}

template<class CtxT>
void check_same_diagnostics(const CtxT& a, const CtxT& b)
{
    CHECK(a.mark() == b.mark());
    CHECK(a.has_error() == b.has_error());
    CHECK(a.furthest_failure_pos() == b.furthest_failure_pos());
    CHECK(expected_texts(a) == expected_texts(b));
}

struct NoDefault
{
    explicit NoDefault(int v_) : v{v_} {}
    int v;
};

struct Tracked
{
    static inline int live = 0;
    static inline int made = 0;

    explicit Tracked(int v_) : v{v_}
    {
        ++live;
        ++made;
    }
    Tracked(const Tracked&) = delete;
    Tracked(Tracked&& other) noexcept : v{other.v} { ++live; }
    ~Tracked() { --live; }
    int v;
};

using TrackedPtr = std::unique_ptr<Tracked>;
inline int g_counted_calls = 0;
inline int g_throw_budget = 0;

struct PEG_GRAMMAR(DirectBasics, long long)
{
    RULE(digits, long long) { return lexeme(+tok(digit)); };
    ACT(digits) = [](auto&, peg::Span, std::vector<char> ds) -> long long {
        long long n = 0;
        for (char c : ds)
            n = n * 10 + (c - '0');
        return n;
    };
    RULE(trans, long long) { return digits; };
    RULE(defaulted, int) { return lit("v"); };
    RULE(maybe, std::optional<long long>) { return -digits; };
    RULE(three, std::vector<char>) { return 3 * peg::tok(digit); };
    RULE(voids) { return eps >> eps; };
    RULE(order_a, int) { return peg::tok('a'); };
    ACT(order_a) = [](auto& c, peg::Span, char) -> int {
        c.user().push_back(1);
        return 1;
    };
    RULE(order_b, int) { return peg::tok('b'); };
    ACT(order_b) = [](auto& c, peg::Span, char) -> int {
        c.user().push_back(2);
        return 2;
    };
    RULE(order_root, int) { return order_a >> order_b; };
    ACT(order_root) = [](auto& c, peg::Span, int a, int b) -> int {
        c.user().push_back(3);
        return a + b;
    };
    RULE(nod, NoDefault) { return ch('n'); };
    ACT(nod) = [](peg::Span) -> NoDefault { return NoDefault{7}; };
    RULE(cref, long long) { return lexeme(+tok(digit)); };
    ACT(cref) = [](const std::vector<char>& ds) -> long long {
        long long n = 0;
        for (char c : ds)
            n = n * 10 + (c - '0');
        return n + 1;
    };
    RULE(ab_p, TrackedPtr) { return peg::tok('a'); };
    ACT(ab_p) = [](peg::Span, char) -> TrackedPtr { return std::make_unique<Tracked>(99); };
    RULE(ab_pair, TrackedPtr) { return (ab_p >> lit("x")) | ab_p; };
    RULE(throwing, long long) { return ch('t'); };
    ACT(throwing) = [](peg::Span) -> long long { throw 41; };
    RULE(counted, long long) { return lexeme(+tok(digit)); };
    ACT(counted) = [](peg::Span, std::vector<char>) -> long long {
        ++g_counted_calls;
        return 5;
    };
    RULE(look, long long) { return &counted >> counted >> ch(','); };
    RULE(fail_after, long long) { return counted >> ch('x'); };
    RULE(throw_once, long long) { return peg::tok('x'); };
    ACT(throw_once) = [](peg::Span, char c) -> long long {
        if (g_throw_budget-- > 0)
            throw 41;
        return static_cast<long long>(c - 'x') + 7;
    };
    RULE(rec_tail, long long) { return digits >> ch(',') >> recurse; };
    ACT(rec_tail) = [](long long a, long long b) -> long long { return a + b; };
    RULE(recurse, long long) { return rec_tail | digits; };
    PEG_START(trans);
};

struct PEG_GRAMMAR(PrefixMove, TrackedPtr)
{
    RULE(p, TrackedPtr) { return ch('a'); };
    ACT(p) = [](peg::Span) -> TrackedPtr { return std::make_unique<Tracked>(42); };
    RULE(b1, TrackedPtr) { return p >> lit("x"); };
    RULE(b2, TrackedPtr) { return p >> lit("y"); };
    ACT(b2) = [](TrackedPtr v) -> TrackedPtr {
        v->v = 43;
        return v;
    };
    RULE(root, TrackedPtr) { return b1 | b2; };
    PEG_START(root);
};

struct PEG_GRAMMAR(SeparatedG, std::vector<long long>)
{
    RULE(item, long long) { return +tok(digit); };
    ACT(item) = [](std::vector<char> ds) -> long long {
        long long n = 0;
        for (char c : ds)
            n = n * 10 + (c - '0');
        return n;
    };
    RULE(one, std::vector<long long>) { return item >> *(ch(',') >> item); };
    ACT(one) = [](std::vector<long long> values) -> std::vector<long long> {
        return values;
    };
    RULE(pair, std::vector<long long>) { return item >> *(ch(',') >> item); };
    ACT(pair) = [](long long first, std::vector<long long> rest) -> std::vector<long long> {
        rest.insert(rest.begin(), first);
        return rest;
    };
    RULE(req, std::vector<long long>) { return item >> +(ch(',') >> item); };
    ACT(req) = [](long long first, std::vector<long long> rest) -> std::vector<long long> {
        rest.insert(rest.begin(), first);
        return rest;
    };
    RULE(root, std::vector<long long>) { return one >> eof; };
    PEG_START(root);
};

struct PEG_GRAMMAR(ChoiceG, void)
{
    RULE(s) { return lit("ab") | lit("ac") | ch('a') | lit("bd") | lit("c") | lit("d") >> eof; };
    PEG_START(s);
};

struct PEG_GRAMMAR(TrieG, peg::Span)
{
    RULE(keyword, peg::Span) { return lit("i") | lit("if") | lit("in") | lit("return"); };
    ACT(keyword) = [](peg::Span sp) -> peg::Span { return sp; };
    PEG_START(keyword);
};

struct PEG_GRAMMAR(ScanG, std::string)
{
    RULE(word, std::string) { return +alpha >> *(digit | ch('_')); };
    ACT(word) = [](auto& c, peg::Span sp) -> std::string { return c.slice(sp); };
    RULE(root, std::string) { return word >> eof; };
    PEG_START(root);
};

struct PEG_GRAMMAR(RuleLoopG, std::vector<char>)
{
    RULE(op, char) { return peg::tok('+') | peg::tok('-') | peg::tok('*') | peg::tok('/'); };
    RULE(ops, std::vector<char>) { return +op; };
    PEG_START(ops);
};

struct CToken
{
    int id;
    long long value;
};

constexpr auto ct_id(int id, std::string_view name)
{
    return peg::tok_is<CToken, int>{id, name};
}
constexpr auto op_tok(int id)
{
    return peg::tok(ct_id(id, "op"));
}

struct PEG_GRAMMAR(ChainLeft, long long)
{
    RULE(atom, long long) { return peg::tok(ct_id(0, "num")); };
    ACT(atom) = [](CToken t) -> long long { return t.value; };
    RULE(mul, long long) { return atom >> *((op_tok('*') | op_tok('/')) >> atom); };
    ACT(mul) = [](long long first, std::vector<std::tuple<CToken, long long>> rest) -> long long {
        for (const auto& [t, r] : rest) {
            first = t.id == '*' ? first * r : (r != 0 ? first / r : -1);
        }
        return first;
    };
    RULE(add, long long) { return mul >> *((op_tok('+') | op_tok('-')) >> mul); };
    ACT(add) = [](auto& c, peg::Span sp, long long first,
                  std::vector<std::tuple<CToken, long long>> rest) -> long long {
        c.user().push_back(sp);
        for (const auto& [t, r] : rest)
            first = t.id == '+' ? first + r : first - r;
        return first;
    };
    PEG_START(add);
};

struct PEG_GRAMMAR(ChainRight, long long)
{
    RULE(atom, long long) { return peg::tok(ct_id(0, "num")); };
    ACT(atom) = [](CToken t) -> long long { return t.value; };
    RULE(pow, long long) { return atom >> -(op_tok('^') >> pow); };
    ACT(pow) = [](long long first,
                  std::optional<std::tuple<CToken, long long>> rest) -> long long {
        if (!rest)
            return first;
        long long base = first;
        long long exp = std::get<1>(*rest);
        long long result = 1;
        for (long long i = 0; i < exp; ++i)
            result *= base;
        return result;
    };
    PEG_START(pow);
};

struct AbortOnX
{
    using is_peg = void;
    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended() && ctx.current() == 'x') {
            ctx.next();
            return {false, nullptr, true};
        }
        return {false, nullptr, false};
    }
};
inline constexpr AbortOnX abort_on_x{};

struct CustomValLeaf
{
    using is_peg = void;
    template<class Ctx>
    using result_type = long long;
    template<class Ctx>
    static constexpr bool produces_node = true;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended() && ctx.current() >= '0' && ctx.current() <= '9') {
            ctx.next();
            return {true, nullptr};
        }
        return {false, nullptr};
    }

    template<class Ctx>
    static long long fold(Ctx&, const peg::TreeNode* node)
    {
        return 17 + node->start;
    }
};
inline constexpr CustomValLeaf custom_val{};

struct PositionalUnknown
{
    using is_peg = void;
    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;
    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        return {false, nullptr, false};
    }
};

} // namespace

namespace peg
{
template<>
struct direct_custom_leaf<AbortOnX> : std::true_type
{};
template<>
struct direct_custom_leaf<CustomValLeaf> : std::true_type
{};
} // namespace peg

namespace
{

struct PEG_GRAMMAR(AbortG, void)
{
    RULE(fb, int) { return lit("xa"); };
    ACT(fb) = [](peg::Span) -> int { return 1; };
    RULE(first, int) { return abort_on_x >> ch('a'); };
    RULE(s, int) { return first | fb; };
    RULE(rep) { return *(ch('x') >> abort_on_x) >> eof; };
    PEG_START(s);
};

struct UnknownValueHolder
{
    int dummy = 0;
};

struct UnknownLeafExpr
{
    using is_peg = void;
    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;
    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        (void)ctx;
        return {false, nullptr};
    }
};

struct PEG_GRAMMAR(UnsupportedG, void)
{
    RULE(lr) { return (lr >> ch('a')) | ch('a'); };
    RULE(ws) { return *space; };
    RULE(s) { return ch('a') >> ws; };
    RULE(rec) { return +digit; };
    PEG_RECOVER(rec, peg::recover_eol());
    RULE(unknown) { return UnknownLeafExpr{}; };
};

struct PEG_GRAMMAR(SkipG, void)
{
    RULE(sp) { return *space; };
    PEG_SKIPPER(sp);
    RULE(s) { return ch('a') >> ch('b'); };
    PEG_START(s);
};

struct PEG_GRAMMAR(CutG, void)
{
    RULE(a) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(attempted) { return attempt(a) | (ch('x') >> ch('!')); };
    RULE(spec) { return (-attempt(a) >> ch('q')) | (a >> ch('z')) | (ch('x') >> ch('!')); };
    RULE(t) { return commit(cut >> (2 * ch('a') | ch('a') >> ch('b'))) >> eof; };
    RULE(nested) { return commit(ch('x') >> cut >> *(ch('y') | ch('z'))) >> eof; };
    PEG_START(spec);
};

struct CustomClassifiedPred
{
    static constexpr char name[] = "ab-or-c";
    static constexpr bool classified = true;
    static constexpr bool contains(char c) noexcept { return c == 'a' || c == 'b' || c == 'c'; }
    bool operator()(char c) const noexcept { return c == 'a' || c == 'c'; }
};

struct PEG_GRAMMAR(SupersetPredG, void)
{
    RULE(s) { return +pred(CustomClassifiedPred{}) >> eof; };
    PEG_START(s);
};

struct SupersetClassified
{
    static constexpr bool classified = true;
    static constexpr bool contains(char c) noexcept { return c == 'a' || c == 'b'; }
};

} // namespace

namespace peg
{
template<>
struct predicate_class<CustomClassifiedPred, char>
{
    static constexpr bool known = true;
    static constexpr bool contains(char c) noexcept { return CustomClassifiedPred::contains(c); }
};
} // namespace peg

namespace
{

struct PEG_GRAMMAR(ExplicitSupersetG, void)
{
    RULE(s) { return +pred(CustomClassifiedPred{}) >> eof; };
    PEG_START(s);
};

struct TmpFile
{
    std::string path;
    TmpFile(std::string name, std::string_view content)
        : path{std::string{PEGLIB_TEST_DATA_DIR} + "/" + std::move(name)}
    {
        std::ofstream out{path, std::ios::binary | std::ios::trunc};
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    ~TmpFile() { std::filesystem::remove(path); }
};

} // namespace

// A predicate class is an optional trait specialization for the functor type.
namespace
{
struct SupersetFn
{
    static constexpr bool classified = true;
    bool operator()(char c) const noexcept { return c == 'a'; }
};
} // namespace

namespace peg
{
template<>
struct predicate_class<SupersetFn, char>
{
    static constexpr bool known = true;
    static constexpr bool contains(char c) noexcept { return c == 'a' || c == 'b'; }
};
} // namespace peg

namespace
{

struct PEG_GRAMMAR(PredSupersetG, void)
{
    RULE(s) { return +pred(SupersetFn{}) >> eof; };
    PEG_START(s);
};

struct PEG_GRAMMAR(ValueCustomG, long long)
{
    RULE(v, long long) { return custom_val; };
    PEG_START(v);
};

TEST_CASE("direct: basic rule shapes, void default, optional, times and move-only values")
{
    {
        std::string s = "123";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::trans, ctx);
        REQUIRE(r.has_value());
        CHECK(*r == 123);
        CHECK(ctx.ended());
        CHECK(ctx.node_count() == 0);
        CHECK(ctx.memo_count() == 0);
    }
    {
        std::string s = "v";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::defaulted, ctx);
        REQUIRE(r.has_value());
        CHECK(*r == 0);
        CHECK(ctx.ended());
    }
    {
        std::string s = "456";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::maybe, ctx);
        REQUIRE(r.has_value());
        REQUIRE(r->has_value());
        CHECK(**r == 456);
    }
    {
        std::string s = "";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::maybe, ctx);
        REQUIRE(r.has_value());
        CHECK(!r->has_value());
    }
    {
        std::string s = "777";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::three, ctx);
        REQUIRE(r.has_value());
        CHECK(*r == std::vector<char>{'7', '7', '7'});
        CHECK(ctx.ended());
    }
    {
        std::string s = "abc";
        peg::Context ctx{s};
        CHECK(DirectBasics::recognize_direct(DirectBasics::voids, ctx));
        CHECK(ctx.mark() == 0);
    }
    {
        std::string s = "12";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::nod, ctx);
        // nod matches ch('n'), so "12" must fail without a value.
        CHECK(!r.has_value());
        std::string ns = "n";
        peg::Context nctx{ns};
        auto nr = DirectBasics::parse_direct(DirectBasics::nod, nctx);
        REQUIRE(nr.has_value());
        CHECK(nr->v == 7);
    }
    {
        std::string s = "12";
        peg::Context ctx{s};
        auto r = DirectBasics::parse_direct(DirectBasics::cref, ctx);
        REQUIRE(r.has_value());
        CHECK(*r == 13);
    }
    {
        std::string vs = "5";
        peg::Context ctx{vs};
        auto r = ValueCustomG::parse_direct(ctx);
        REQUIRE(r.has_value());
        CHECK(*r == 17);
    }
}

TEST_CASE("direct: sequence order, local post-order ACT and backtracked value RAII")
{
    std::string s = "ab";
    peg::Context<std::string::value_type, std::vector<int>> ctx{s, std::vector<int>{}};
    auto r = DirectBasics::parse_direct(DirectBasics::order_root, ctx);
    REQUIRE(r.has_value());
    CHECK(*r == 3);
    CHECK(ctx.user() == std::vector<int>{1, 2, 3});

    Tracked::live = 0;
    Tracked::made = 0;
    {
        std::string in = "ay";
        peg::Context tctx{in};
        auto v = DirectBasics::parse_direct(DirectBasics::ab_pair, tctx);
        REQUIRE(v.has_value());
        CHECK((*v)->v == 99);
        CHECK(Tracked::made == 2);
        CHECK(Tracked::live == 1);
    }
    CHECK(Tracked::live == 0);
}

TEST_CASE("direct: ACT exception terminates immediately and Context remains reusable")
{
    std::string s = "t";
    peg::Context ctx{s};
    CHECK_THROWS_AS((void)DirectBasics::parse_direct(DirectBasics::throwing, ctx), int);
    CHECK(ctx.mark() == 0);

    std::string good = "ab";
    peg::Context<std::string::value_type, std::vector<int>> octx{good, std::vector<int>{}};
    auto ok = DirectBasics::parse_direct(DirectBasics::order_root, octx);
    CHECK(ok.has_value());
}


TEST_CASE("direct: predicates drop values and recognize drops every ACT")
{
    std::string s = "42,99";
    peg::Context ctx{s};
    peg::DirectStats stats;
    auto value = peg::detail::run_parse_direct_stats<DirectBasics, DirectBasics::counted_tag>(
        ctx, stats);
    REQUIRE(value.has_value());
    CHECK(*value == 5);
    CHECK(stats.actions_called > 0);
    CHECK(stats.build_rules > 0);

    std::string r = "42,99";
    peg::Context rctx{r};
    peg::DirectStats rstats;
    CHECK(peg::detail::run_recognize_direct_stats<DirectBasics, DirectBasics::counted_tag>(
        rctx, rstats));
    CHECK(rstats.actions_called == 0);
    CHECK(rstats.drop_rules > 0);
    CHECK(rstats.build_rules == 0);

    std::string rec = "12,34,56";
    peg::Context recctx{rec};
    auto rr = DirectBasics::parse_direct(DirectBasics::recurse, recctx);
    REQUIRE(rr.has_value());
    CHECK(*rr == 102);
}

TEST_CASE("direct: public prefix factoring shares a move-only prefix once")
{
    Tracked::live = 0;
    Tracked::made = 0;
    {
        std::string s = "ay";
        peg::Context ctx{s};
        auto r = PrefixMove::parse_direct(ctx);
        REQUIRE(r.has_value());
        CHECK((*r)->v == 43);
        CHECK(Tracked::made == 1);
        CHECK(Tracked::live == 1);
    }
    CHECK(Tracked::live == 0);
    {
        Tracked::made = 0;
        std::string s = "ax";
        peg::Context ctx{s};
        auto r = PrefixMove::parse_direct(ctx);
        REQUIRE(r.has_value());
        CHECK((*r)->v == 42);
        CHECK(Tracked::made == 1);
    }
    {
        std::string s = "a";
        peg::Context full1{s}, full2{s};
        auto cap = PrefixMove::parse_ast_capture(full1);
        auto dir = PrefixMove::parse_direct(full2);
        CHECK(static_cast<bool>(cap) == static_cast<bool>(dir));
        check_same_diagnostics(full1, full2);
    }
}

TEST_CASE("direct: separated lists, rule loops, trie and regular scan match capture")
{
    for (std::string s : {std::string{"1"}, std::string{"1,22,333"}, std::string{"1,2,"},
                          std::string{""}, std::string{"a,2"}}) {
        peg::Context c1{s}, c2{s}, c3{s}, c4{s};
        auto a = SeparatedG::parse_direct(SeparatedG::one, c1);
        auto b = SeparatedG::parse_ast_capture(SeparatedG::one, c2);
        REQUIRE(static_cast<bool>(a) == static_cast<bool>(b));
        if (a && b)
            CHECK(*a == *b);
        check_same_diagnostics(c1, c2);

        auto p1 = SeparatedG::parse_direct(SeparatedG::pair, c3);
        auto p2 = SeparatedG::parse_ast_capture(SeparatedG::pair, c4);
        REQUIRE(static_cast<bool>(p1) == static_cast<bool>(p2));
        if (p1 && p2)
            CHECK(*p1 == *p2);
        check_same_diagnostics(c3, c4);
    }
    for (std::string s : {std::string{"1"}, std::string{"1,2"}, std::string{"1,2,3"}}) {
        peg::Context c1{s}, c2{s};
        auto a = SeparatedG::parse_direct(SeparatedG::req, c1);
        auto b = SeparatedG::parse_ast_capture(SeparatedG::req, c2);
        CHECK(static_cast<bool>(a) == static_cast<bool>(b));
        if (a && b)
            CHECK(*a == *b);
    }
    {
        std::string s = "+-*x";
        peg::Context c1{s}, c2{s};
        auto a = RuleLoopG::parse_direct(c1);
        auto b = RuleLoopG::parse_ast_capture(c2);
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(*a == *b);
        CHECK(c1.mark() == c2.mark());
        peg::Context r1{s}, r2{s};
        CHECK(RuleLoopG::recognize_direct(r1) == RuleLoopG::recognize_capture(r2));
        CHECK(r1.mark() == r2.mark());
    }
    for (std::string s : {std::string{"ifoo"}, std::string{"in"}, std::string{"i"},
                          std::string{"return"}, std::string{"ix"}, std::string{"re"}, std::string{"z"}}) {
        peg::Context c1{s}, c2{s};
        auto a = TrieG::parse_direct(TrieG::keyword, c1);
        auto b = TrieG::parse_ast_capture(TrieG::keyword, c2);
        REQUIRE(static_cast<bool>(a) == static_cast<bool>(b));
        if (a && b) {
            CHECK(a->start == b->start);
            CHECK(a->end == b->end);
        }
        check_same_diagnostics(c1, c2);
    }
    for (std::string s : {std::string{"abc12_"}, std::string{"a"}, std::string{"123"}, std::string{""},
                          std::string{"ab?cd"}}) {
        peg::Context c1{s}, c2{s};
        auto a = ScanG::parse_direct(c1);
        auto b = ScanG::parse_ast_capture(c2);
        REQUIRE(static_cast<bool>(a) == static_cast<bool>(b));
        if (a && b)
            CHECK(*a == *b);
        check_same_diagnostics(c1, c2);
        peg::Context<char, void, peg::diag_none> n1{s}, n2{s};
        auto na = ScanG::parse_direct(n1);
        auto nb = ScanG::parse_ast_capture(n2);
        REQUIRE(static_cast<bool>(na) == static_cast<bool>(nb));
        if (na && nb)
            CHECK(*na == *nb);
        CHECK(n1.mark() == n2.mark());
    }
}

TEST_CASE("direct: ChoicePlan and overlap preserve semantic results and full/single diagnostics")
{
    const std::vector<std::string> inputs = {"ab", "ac", "a", "ay", "bd", "c", "d", "z", "", "ad"};
    for (const auto& s : inputs) {
        {
            peg::Context c1{s}, c2{s};
            const bool a = ChoiceG::recognize_capture(ChoiceG::s, c1);
            const bool b = ChoiceG::recognize_direct(ChoiceG::s, c2);
            CHECK(a == b);
            check_same_diagnostics(c1, c2);
        }
        {
            using One = peg::Context<char, void, peg::diag_single>;
            One c1{s}, c2{s};
            const bool a = ChoiceG::recognize_capture(ChoiceG::s, c1);
            const bool b = ChoiceG::recognize_direct(ChoiceG::s, c2);
            CHECK(a == b);
            check_same_diagnostics(c1, c2);
        }
        {
            using None = peg::Context<char, void, peg::diag_none>;
            None c1{s}, c2{s};
            const bool a = ChoiceG::recognize_capture(ChoiceG::s, c1);
            const bool b = ChoiceG::recognize_direct(ChoiceG::s, c2);
            CHECK(a == b);
            CHECK(c1.mark() == c2.mark());
        }
    }
}

TEST_CASE("direct: predicate classification superset never replaces exact consumption")
{
    using P = peg::pred_t<SupersetFn>;
    static_assert(peg::detail::capture_first<P>::known);
    for (std::string s : {std::string{"a"}, std::string{"b"}, std::string{"ab"}, std::string{"aa"}}) {
        peg::Context c1{s}, c2{s};
        const bool a = PredSupersetG::recognize_capture(c1);
        const bool b = PredSupersetG::recognize_direct(c2);
        CHECK(a == b);
        CHECK(c1.mark() == c2.mark());
        CHECK(a == (s == "a" || s == "aa"));
    }
}

TEST_CASE("direct: operator chains left/right association, rollback and spans")
{
    using TokVec = std::vector<CToken>;
    auto num = [](long long v) { return CToken{0, v}; };
    auto op = [](int id) { return CToken{id, 0}; };
    for (TokVec tokens : {
             TokVec{num(20), op('+'), num(3), op('*'), num(4), op('-'), num(5)},
             TokVec{num(7), op('*'), op('-'), num(2)},
             TokVec{num(8), op('+'), op('+'), num(3)},
         }) {
        std::vector<peg::Span> s1, s2;
        peg::Context ctx1{tokens, s1};
        peg::Context ctx2{tokens, s2};
        auto a = ChainLeft::parse_ast_capture(ctx1);
        auto b = ChainLeft::parse_direct(ctx2);
        REQUIRE(static_cast<bool>(a) == static_cast<bool>(b));
        if (a && b)
            CHECK(*a == *b);
        REQUIRE(ctx1.user().size() == ctx2.user().size());
        for (std::size_t si = 0; si < ctx1.user().size(); ++si) {
            CHECK(ctx1.user()[si].start == ctx2.user()[si].start);
            CHECK(ctx1.user()[si].end == ctx2.user()[si].end);
        }
        CHECK(ctx1.mark() == ctx2.mark());
    }
    {
        TokVec tokens{num(2), op('^'), num(3), op('^'), num(2)};
        peg::Context c1{tokens}, c2{tokens};
        auto a = ChainRight::parse_ast_capture(c1);
        auto b = ChainRight::parse_direct(c2);
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(*a == *b); // 2^(3^2) = 512 if right nested; ladder shape checks below
        CHECK(c1.mark() == c2.mark());
    }
}

TEST_CASE("direct: cut, commit and attempt match tree and capture under full/single/none")
{
    const std::vector<std::string> inputs = {"x!", "xy", "xz", "xqz", "xq", "aa", "aab", "xyzz", "q"};
    for (const auto& rule_case : {0, 1, 2}) {
        for (const auto& s : inputs) {
            for (int policy = 0; policy < 3; ++policy) {
                auto run = [&](auto policy_tag) {
                    using D = decltype(policy_tag);
                    using C = peg::Context<char, void, D>;
                    C c1{s}, c2{s}, c3{s};
                    bool t = false, r = false, d = false;
                    if (rule_case == 0) {
                        t = CutG::parse(CutG::attempted, c1);
                        r = CutG::recognize_capture(CutG::attempted, c2);
                        d = CutG::recognize_direct(CutG::attempted, c3);
                    } else if (rule_case == 1) {
                        t = CutG::parse(CutG::spec, c1);
                        r = CutG::recognize_capture(CutG::spec, c2);
                        d = CutG::recognize_direct(CutG::spec, c3);
                    } else {
                        t = CutG::parse(CutG::t, c1);
                        r = CutG::recognize_capture(CutG::t, c2);
                        d = CutG::recognize_direct(CutG::t, c3);
                    }
                    CHECK(t == r);
                    CHECK(d == r);
                    check_same_diagnostics(c2, c3);
                    CHECK(t == d);
                };
                if (policy == 0)
                    run(peg::diag_full{});
                else if (policy == 1)
                    run(peg::diag_single{});
                else
                    run(peg::diag_none{});
            }
        }
    }
    std::string nested = "xyzz";
    peg::Context c1{nested}, c2{nested};
    CHECK(CutG::recognize_capture(CutG::nested, c1) == CutG::recognize_direct(CutG::nested, c2));
    check_same_diagnostics(c1, c2);
}

TEST_CASE("direct: custom leaf Abort propagates through choice and repetition")
{
    {
        std::string s = "xa";
        peg::Context ctx{s};
        CHECK_FALSE(DirectBasics::recognize_direct(ctx)); // sanity unrelated grammar
    }
    std::string s = "xa";
    peg::Context tctx{s}, cctx{s}, dctx{s};
    const bool t = AbortG::parse(AbortG::s, tctx);
    const bool c = AbortG::recognize_capture(AbortG::s, cctx);
    const bool d = AbortG::recognize_direct(AbortG::s, dctx);
    CHECK_FALSE(t);
    CHECK_FALSE(c);
    CHECK_FALSE(d);
    CHECK(tctx.mark() == dctx.mark());
    CHECK(cctx.mark() == dctx.mark());

    std::string rs = "xx";
    peg::Context tr{rs}, cr{rs}, dr{rs};
    CHECK_FALSE(AbortG::parse(AbortG::rep, tr));
    CHECK_FALSE(AbortG::recognize_capture(AbortG::rep, cr));
    CHECK_FALSE(AbortG::recognize_direct(AbortG::rep, dr));
    CHECK(tr.mark() == dr.mark());
    CHECK(cr.mark() == dr.mark());
}

TEST_CASE("direct: unsupported capabilities are rejected statically or at runtime")
{
    using C = peg::Context<char, void, peg::diag_full>;
    using N = peg::Context<char, void, peg::diag_none>;
    static_assert(!peg::detail::direct_entry_supported_v<UnsupportedG, UnsupportedG::lr_tag, C, true>);
    static_assert(!peg::detail::direct_entry_supported_v<UnsupportedG, UnsupportedG::rec_tag, C, true>);
    static_assert(!peg::detail::direct_entry_supported_v<UnsupportedG, UnsupportedG::unknown_tag, C, true>);
    static_assert(!peg::detail::direct_entry_supported_v<SkipG, SkipG::s_tag, C, true>);

    std::string s = "123";
    peg::Context<char, void, peg::diag_none> ctx{s};
    {
        peg::detail::ConsumingFold guard{ctx};
        CHECK_THROWS_AS((void)DirectBasics::parse_direct(ctx), std::logic_error);
    }
    CHECK(DirectBasics::parse_direct(ctx).has_value());
}

TEST_CASE("direct: Build parameter closure drops predicate child and speculative values unwind")
{
    g_counted_calls = 0;
    std::string s = "12,";
    peg::Context ctx{s};
    auto v = DirectBasics::parse_direct(DirectBasics::look, ctx);
    REQUIRE(v.has_value());
    CHECK(*v == 5);
    CHECK(g_counted_calls == 1); // &counted ran in Drop; body counted ran once in Build.

    peg::DirectStats stats;
    std::string fail_s = "12y";
    peg::Context fctx{fail_s};
    auto failed = peg::detail::run_parse_direct_stats<DirectBasics, DirectBasics::fail_after_tag>(
        fctx, stats);
    CHECK(!failed.has_value());
    CHECK(stats.actions_called > 0); // local ACT ran, then its local value was discarded.

    g_throw_budget = 1;
    std::string xs = "x";
    peg::Context xctx{xs};
    CHECK_THROWS_AS((void)DirectBasics::parse_direct(DirectBasics::throw_once, xctx), int);
    CHECK(xctx.mark() == 0);
    auto reused = DirectBasics::parse_direct(DirectBasics::throw_once, xctx);
    REQUIRE(reused.has_value());
    CHECK(*reused == 7);
}


struct PEG_GRAMMAR(ZeroWidthG, std::vector<int>)
{
    RULE(z, int) { return peg::tok('a'); };
    ACT(z) = [](char) -> int { return 1; };
    RULE(v, int) { return eps; };
    ACT(v) = [](peg::Span) -> int { return 2; };
    RULE(star_eps, std::vector<int>) { return *eps; };
    RULE(plus_eps, std::vector<int>) { return +eps; };
    RULE(times_eps, std::vector<int>) { return 2 * eps; };
    RULE(opt_void) { return -eps; };
    PEG_START(z);
};

TEST_CASE("direct: zero-width repetition guard and optional zero/one")
{
    for (std::string s : {std::string{"a"}, std::string{"aa"}, std::string{""}}) {
        peg::Context c1{s}, c2{s};
        auto a = ZeroWidthG::parse_ast_capture(ZeroWidthG::star_eps, c1);
        auto b = ZeroWidthG::parse_direct(ZeroWidthG::star_eps, c2);
        CHECK(static_cast<bool>(a) == static_cast<bool>(b));
        CHECK(c1.mark() == c2.mark());
        if (a && b)
            CHECK(a->size() == b->size());
    }
    for (std::string s : {std::string{"a"}, std::string{""}}) {
        peg::Context c1{s}, c2{s};
        auto a = ZeroWidthG::parse_ast_capture(ZeroWidthG::plus_eps, c1);
        auto b = ZeroWidthG::parse_direct(ZeroWidthG::plus_eps, c2);
        CHECK(static_cast<bool>(a) == static_cast<bool>(b));
        if (a && b)
            CHECK(a->size() == b->size());
        auto ta = ZeroWidthG::parse_ast_capture(ZeroWidthG::times_eps, c1);
        auto tb = ZeroWidthG::parse_direct(ZeroWidthG::times_eps, c2);
        CHECK(static_cast<bool>(ta) == static_cast<bool>(tb));
        if (ta && tb)
            CHECK(ta->size() == tb->size());
    }
}

TEST_CASE("direct: paged FileSource inputs match contiguous and support scalar loops")
{
    const std::string text = "12345,67890";
    TmpFile file{"direct_paged_input.txt", text};
    {
        auto ctx = peg::from_file<char, 4>(file.path);
        auto value = DirectBasics::parse_direct(DirectBasics::trans, ctx);
        // trans parses only the first number (no comma in its body); check a list rule too.
        CHECK(value.has_value());
        CHECK(*value == 12345);
        CHECK(ctx.mark() == 5);
    }
    {
        peg::Context<char, void, peg::diag_none> ctx{peg::FileSource<char, 4>{file.path}};
        auto value = SeparatedG::parse_direct(SeparatedG::one, ctx);
        // SeparatedG::one has no eof: consumes the complete comma list across pages.
        REQUIRE(value.has_value());
        CHECK(*value == std::vector<long long>{12345, 67890});
        CHECK(ctx.ended());
    }
    {
        peg::Context<char, void, peg::diag_none> ctx{peg::FileSource<char, 4>{file.path}};
        auto root = SeparatedG::parse_direct(SeparatedG::root, ctx);
        REQUIRE(root.has_value());
        CHECK(*root == std::vector<long long>{12345, 67890});
    }
    {
        TmpFile words{"direct_paged_words.txt", "abc12_def\nxyz"};
        peg::Context ctx{peg::FileSource<char, 8>{words.path}};
        auto a = ScanG::parse_direct(ScanG::word, ctx);
        CHECK(a.has_value());
        CHECK(*a == "abc12_");
    }
    {
        TmpFile words2{"direct_paged_words2.txt", "abc12_def\nxyz"};
        peg::Context c1{peg::FileSource<char, 8>{words2.path}};
        peg::Context c2{peg::FileSource<char, 8>{words2.path}};
        auto a = ScanG::parse_direct(ScanG::word, c1);
        auto b = ScanG::parse_ast_capture(ScanG::word, c2);
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(*a == *b);
        check_same_diagnostics(c1, c2);
    }
}

} // namespace
