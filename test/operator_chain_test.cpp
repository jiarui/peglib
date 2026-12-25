// Precedence ladder chain reduction on RecognitionTable: fixed value_type
// chain hooks (chain_begin / chain_pre_rhs / chain_step with rhs_tok /
// chain_finish) verified against independent typed SemanticActions over
// curated and random token sequences, plus rec_chain_v / RecChain plan shape.
#include "doctest.h"

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "support.hpp"

namespace
{

struct Tok
{
    int id = 0;
};

enum : int
{
    tk_number = 1000,
    tk_name,
    tk_le = 1100,
    tk_ge,
    tk_ne,
    tk_eq,
    tk_cat,
    tk_idiv,
    tk_semi
};

std::string spelled(int id)
{
    switch (id) {
    case '|':
        return "|";
    case '&':
        return "&";
    case '<':
        return "<";
    case '>':
        return ">";
    case tk_le:
        return "<=";
    case tk_ge:
        return ">=";
    case tk_ne:
        return "~=";
    case tk_eq:
        return "==";
    case tk_cat:
        return "..";
    case '+':
        return "+";
    case '-':
        return "-";
    case '*':
        return "*";
    case '/':
        return "/";
    case '%':
        return "%";
    case tk_idiv:
        return "//";
    default:
        return "?";
    }
}

} // namespace

struct PEG_GRAMMAR(ChainExpr)
{
    static constexpr auto the(int id) { return tok_is<Tok, int>{id}; }
    static constexpr auto op(int id) { return tok(tok_is<Tok, int>{id}); }
    static constexpr auto rel_op()
    {
        return op('<') | op('>') | op(tk_le) | op(tk_ge) | op(tk_ne) | op(tk_eq);
    }
    static constexpr auto add_op() { return op('+') | op('-'); }
    static constexpr auto mul_op() { return op('*') | op('/') | op('%') | op(tk_idiv); }

    RULE(number, std::string) { return the(tk_number); };
    RULE(name, std::string) { return the(tk_name); };
    RULE(paren, std::string) { return the('(') >> exp >> the(')'); };
    RULE(primary, std::string) { return paren | number | name; };

    RULE(mul_exp, std::string) { return primary >> *((mul_op()) >> primary); };
    RULE(add_exp, std::string) { return mul_exp >> *((add_op()) >> mul_exp); };
    RULE(concat_exp, std::string) { return add_exp >> -((op(tk_cat)) >> concat_exp); };
    RULE(rel_exp, std::string) { return concat_exp >> *((rel_op()) >> concat_exp); };
    RULE(and_exp, std::string) { return rel_exp >> *((op('&')) >> rel_exp); };
    RULE(or_exp, std::string) { return and_exp >> *((op('|')) >> and_exp); };
    RULE(exp, std::string) { return or_exp; };
    RULE(program, std::string) { return exp >> eof; };
    PEG_START(exp);
};

static_assert(peg::detail::rec::rec_chain_v<ChainExpr, ChainExpr::or_exp_tag>);
static_assert(peg::detail::rec::RecChain<ChainExpr, ChainExpr::or_exp_tag>::count == 6);
static_assert(
    std::is_same_v<typename peg::detail::rec::RecChain<ChainExpr, ChainExpr::or_exp_tag>::Base,
                   ChainExpr::primary_tag>);
static_assert(peg::detail::rec::RecChain<ChainExpr, ChainExpr::rel_exp_tag>::count == 4);
static_assert(!peg::detail::rec::rec_chain_v<ChainExpr, ChainExpr::primary_tag>);
static_assert(!peg::detail::rec::rec_chain_v<ChainExpr, ChainExpr::exp_tag>);
static_assert(!peg::detail::rec::rec_chain_v<ChainExpr, ChainExpr::program_tag>);

namespace
{

template<class T>
std::string shown(const T& value)
{
    if constexpr (std::is_same_v<T, std::string>) {
        return value;
    } else {
        return std::to_string(value);
    }
}

std::string build_left(std::string first, const std::vector<std::tuple<Tok, std::string>>& rest)
{
    for (const auto& [token, value] : rest) {
        first = "(" + spelled(token.id) + " " + first + " " + value + ")";
    }
    return first;
}

std::string build_right(std::string first, const std::optional<std::tuple<Tok, std::string>>& rest)
{
    if (rest) {
        return "(" + spelled(std::get<0>(*rest).id) + " " + first + " " + std::get<1>(*rest) + ")";
    }
    return first;
}

struct ChainTyped
{
    struct NumR
    {
        using result_type = std::string;
        std::string operator()(peg::Span) const { return "n"; }
    };
    struct NameR
    {
        using result_type = std::string;
        std::string operator()(peg::Span) const { return "x"; }
    };
    struct ParenR
    {
        using result_type = std::string;
        std::string operator()(peg::Span, std::string inner) const { return "(" + inner + ")"; }
    };
    struct LeftR
    {
        using result_type = std::string;
        std::string operator()(peg::Span,
                               std::string first,
                               std::vector<std::tuple<Tok, std::string>> rest) const
        {
            return build_left(std::move(first), rest);
        }
    };
    struct ConcatR
    {
        using result_type = std::string;
        std::string operator()(peg::Span,
                               std::string first,
                               std::optional<std::tuple<Tok, std::string>> rest) const
        {
            return build_right(std::move(first), rest);
        }
    };

    NumR reducer(ChainExpr::number_tag) { return {}; }
    NameR reducer(ChainExpr::name_tag) { return {}; }
    ParenR reducer(ChainExpr::paren_tag) { return {}; }
    LeftR reducer(ChainExpr::mul_exp_tag) { return {}; }
    LeftR reducer(ChainExpr::add_exp_tag) { return {}; }
    ConcatR reducer(ChainExpr::concat_exp_tag) { return {}; }
    LeftR reducer(ChainExpr::rel_exp_tag) { return {}; }
    LeftR reducer(ChainExpr::and_exp_tag) { return {}; }
    LeftR reducer(ChainExpr::or_exp_tag) { return {}; }
};

struct ChainFixed
{
    using value_type = std::string;

    int reduce_calls = 0;
    int begin_calls = 0;
    int step_calls = 0;
    int pre_rhs_calls = 0;
    int finish_calls = 0;
    int enter_calls = 0;

    template<class Tag>
    void enter(peg::ActionContext&, peg::EntryView)
    {
        ++enter_calls;
    }

    template<class E>
    std::string leaf(peg::ActionContext& actx, peg::Span sp) const
    {
        const Tok& t = actx.input<peg::Context<Tok>>().at(sp.start);
        return spelled(t.id);
    }

    template<class Tag>
    std::string reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<std::string> args)
    {
        ++reduce_calls;
        if constexpr (std::is_same_v<Tag, ChainExpr::number_tag>) {
            return "n";
        } else if constexpr (std::is_same_v<Tag, ChainExpr::name_tag>) {
            return "x";
        } else if constexpr (std::is_same_v<Tag, ChainExpr::paren_tag>) {
            return args.size() == 1 ? "(" + args[0] + ")" : std::string{"()"};
        } else {
            return args.empty() ? std::string{} : args[0];
        }
    }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {
        ++begin_calls;
    }

    template<class LevelTag>
    std::string chain_pre_rhs(peg::ActionContext&, std::string acc, const std::string&)
    {
        ++pre_rhs_calls;
        return acc;
    }

    template<class LevelTag>
    std::string chain_step(
        peg::ActionContext&, std::size_t rhs_tok, std::string acc, std::string op, std::string rhs)
    {
        ++step_calls;
        last_rhs_tok = rhs_tok;
        return "(" + op + " " + acc + " " + rhs + ")";
    }

    template<class LevelTag>
    std::string chain_finish(peg::ActionContext&, std::string acc)
    {
        ++finish_calls;
        return acc;
    }

    std::size_t last_rhs_tok = 0;
};

static_assert(peg::FixedValueActions<ChainFixed>);
static_assert(peg::has_chain_begin_v<ChainFixed, ChainExpr::mul_exp_tag>);
static_assert(peg::has_chain_step_rhs_tok_v<ChainFixed, ChainExpr::mul_exp_tag>);
static_assert(!peg::has_chain_step_v<ChainFixed, ChainExpr::mul_exp_tag>);
static_assert(peg::has_chain_pre_rhs_v<ChainFixed, ChainExpr::and_exp_tag>);
static_assert(peg::has_chain_finish_v<ChainFixed, ChainExpr::mul_exp_tag>);

std::vector<Tok> tokens(const std::vector<int>& ids)
{
    std::vector<Tok> out;
    for (const int id : ids) {
        out.push_back(Tok{id});
    }
    return out;
}

constexpr int vocabulary[]{
    tk_name, tk_name, tk_name, tk_number, tk_number, '(', ')', '|', '&', '<', '>',     tk_le,
    tk_ge,   tk_ne,   tk_eq,   tk_cat,    tk_cat,    '+', '-', '*', '/', '%', tk_idiv, tk_semi};

} // namespace

TEST_CASE("operator chain: typed Reducers and fixed chain hooks agree on curated ladders")
{
    struct Case
    {
        std::vector<int> ids;
        const char* expected;
    };
    const Case cases[] = {
        {{tk_number}, "n"},
        {{tk_number, '+', tk_number}, "(+ n n)"},
        {{tk_number, '+', tk_number, '+', tk_number}, "(+ (+ n n) n)"},
        {{tk_number, '-', tk_number, '+', tk_number}, "(+ (- n n) n)"},
        {{tk_number, '*', tk_number, '+', tk_number}, "(+ (* n n) n)"},
        {{tk_number, '+', tk_number, '*', tk_number}, "(+ n (* n n))"},
        {{tk_number, tk_cat, tk_number, tk_cat, tk_number}, "(.. n (.. n n))"},
        {{tk_number, '|', tk_number, '&', tk_number}, "(| n (& n n))"},
        {{'(', tk_number, '+', tk_number, ')', '*', tk_name}, "(* ((+ n n)) x)"},
    };
    for (const auto& c : cases) {
        const std::vector<Tok> toks = tokens(c.ids);
        ChainTyped ta;
        peg::Context<Tok> tctx{toks};
        auto tv = ChainExpr::parse(ChainExpr::exp, tctx, ta);
        REQUIRE(tv.has_value());
        CHECK(*tv == std::string{c.expected});

        ChainFixed fa;
        peg::Context<Tok> fctx{toks};
        auto fv = ChainExpr::parse(ChainExpr::exp, fctx, fa);
        REQUIRE(fv.has_value());
        CHECK(*fv == *tv);
        CHECK(fctx.mark() == tctx.mark());
    }
}

TEST_CASE("operator chain: random token sequences agree between typed and fixed chain reduction")
{
    std::mt19937 rng{20261225u};
    for (int round = 0; round < 1500; ++round) {
        std::vector<Tok> toks;
        const std::size_t len = rng() % 18u;
        toks.reserve(len);
        for (std::size_t i = 0; i < len; ++i) {
            toks.push_back(Tok{vocabulary[rng() % (sizeof(vocabulary) / sizeof(vocabulary[0]))]});
        }
        for (const std::size_t start : {std::size_t{0}, len / 2}) {
            ChainTyped ta;
            peg::Context<Tok> tctx{toks};
            tctx.reset(start);
            auto tv = ChainExpr::parse(ChainExpr::exp, tctx, ta);
            const std::size_t tpos = tctx.mark();

            ChainFixed fa;
            peg::Context<Tok> fctx{toks};
            fctx.reset(start);
            auto fv = ChainExpr::parse(ChainExpr::exp, fctx, fa);
            const std::size_t fpos = fctx.mark();

            CAPTURE(round);
            CAPTURE(start);
            CHECK(tv.has_value() == fv.has_value());
            CHECK(tpos == fpos);
            if (tv && fv) {
                CHECK(*tv == *fv);
            }
        }
    }
}

TEST_CASE("operator chain: sealed table multi-consumer reduce and chain hook counters")
{
    const std::vector<Tok> toks = tokens({tk_number, '*', tk_number, '+', tk_number, '&', tk_name});
    peg::Context<Tok> ctx{toks};
    auto parsed = ChainExpr::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));

    ChainTyped ta;
    ChainFixed fa;
    const std::string tval = parsed.reduce(ta);
    const std::string fval = parsed.reduce(fa);
    CHECK(tval == fval);
    CHECK(tval == "(& (+ (* n n) n) x)");
    CHECK(fa.begin_calls > 0);
    CHECK(fa.step_calls > 0);
    CHECK(fa.pre_rhs_calls > 0); // and_exp level uses chain_pre_rhs
    CHECK(fa.finish_calls > 0);
    CHECK(fa.enter_calls > 0);
    CHECK(fa.reduce_calls > 0);

    // Repeating reduction on the same sealed table is deterministic.
    ChainFixed fa2;
    CHECK(parsed.reduce(fa2) == fval);
    CHECK(fa2.step_calls == fa.step_calls);
}

TEST_CASE("operator chain: failed recognition runs zero fixed chain hooks and Reducers")
{
    const std::vector<Tok> toks = tokens({tk_number, '*', tk_number, '+', tk_semi});
    peg::Context<Tok> ctx{toks};
    ChainFixed fa;
    auto out = ChainExpr::parse(ChainExpr::program, ctx, fa);
    CHECK_FALSE(out.has_value());
    CHECK(fa.reduce_calls == 0);
    CHECK(fa.begin_calls == 0);
    CHECK(fa.step_calls == 0);
    CHECK(fa.pre_rhs_calls == 0);
    CHECK(fa.finish_calls == 0);
    CHECK(fa.enter_calls == 0);
}

TEST_CASE("operator chain: levels entered in the middle and custom shape checks")
{
    const std::vector<Tok> toks = tokens({tk_number, '+', tk_number, tk_cat, tk_name});
    {
        ChainTyped ta;
        peg::Context<Tok> ctx{toks};
        auto v = ChainExpr::parse(ChainExpr::rel_exp, ctx, ta);
        REQUIRE(v.has_value());
        CHECK(*v == "(.. (+ n n) x)");
        CHECK(ctx.ended());
    }
    {
        ChainFixed fa;
        peg::Context<Tok> ctx{toks};
        auto v = ChainExpr::parse(ChainExpr::rel_exp, ctx, fa);
        REQUIRE(v.has_value());
        CHECK(*v == "(.. (+ n n) x)");
    }
    // Non-chain wrapper rules still run through ordinary reduce.
    {
        ChainFixed fa;
        const std::vector<Tok> paren_toks = tokens({'(', tk_number, ')'});
        peg::Context<Tok> ctx{paren_toks};
        auto v = ChainExpr::parse(ChainExpr::program, ctx, fa);
        REQUIRE(v.has_value());
        CHECK(*v == "(n)");
        (void)shown(0);
    }
}
