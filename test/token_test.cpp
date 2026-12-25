// Token-level grammars on RecognitionTable: a Context over a lexer's token
// type instead of characters. Tokens match by id (tok_is / predicate) or by
// tok(...) yielding a Token value; typed Reducers read payloads.
#include "doctest.h"

#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

#include "support.hpp"

struct Token
{
    explicit Token(int i) : id{i} {}
    Token(int i, std::variant<std::monostate, long long, std::string> p)
        : id{i}, payload{std::move(p)}
    {}

    int id = 0;
    std::variant<std::monostate, long long, std::string> payload;
};

inline constexpr int T_PLUS = 1;
inline constexpr int T_NUM = 2;
inline constexpr int T_NAME = 3;
inline constexpr int T_WS = 4;
inline constexpr int T_EOF = 5;

constexpr auto tok_id(int id)
{
    return peg::tok_is<Token, int>{id};
}

constexpr bool not_eof(const Token& t)
{
    return t.id != T_EOF;
}

namespace
{

Token num(long long v)
{
    return Token{T_NUM, v};
}

long long number_value(const peg::Context<Token>& ctx, peg::Span sp)
{
    return std::get<long long>(ctx.at(sp.start).payload);
}

} // namespace

struct PEG_GRAMMAR(TokSum)
{
    RULE(number, long long) { return tok_id(T_NUM); };
    RULE(sum, long long) { return number >> *(tok_id(T_PLUS) >> number); };
    PEG_START(sum);
};

template<class Ctx>
struct TokSumActions
{
    Ctx* input;

    struct NumR
    {
        using result_type = long long;
        const Ctx* input;
        long long operator()(peg::Span sp) const { return number_value(*input, sp); }
    };
    struct SumR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long first, std::vector<long long> rest) const
        {
            for (long long v : rest) {
                first += v;
            }
            return first;
        }
    };

    NumR reducer(TokSum::number_tag) { return {input}; }
    SumR reducer(TokSum::sum_tag) { return {}; }
};

TEST_CASE("token: a token stream folds to a value, payloads read through ctx.at")
{
    std::vector<Token> tokens{num(1), Token{T_PLUS}, num(2), Token{T_PLUS}, num(20)};
    peg::Context ctx{tokens};
    static_assert(std::is_same_v<decltype(ctx.current()), const Token&>);
    static_assert(std::is_same_v<decltype(ctx.at(0)), const Token&>);
    CHECK(&ctx.current() == &tokens.front());
    CHECK(&ctx.at(1) == &tokens[1]);

    TokSumActions<peg::Context<Token>> actions{&ctx};
    auto sum = TokSum::parse(ctx, actions);
    static_assert(std::is_same_v<decltype(sum), std::optional<long long>>);
    REQUIRE(sum.has_value());
    CHECK(*sum == 23);
    CHECK(ctx.ended());

    ctx.reset(0);
    auto sealed = TokSum::parse(ctx);
    REQUIRE(static_cast<bool>(sealed));
    CHECK(sealed.reduce(actions) == 23);

    const std::vector<Token> cut_short{num(1), Token{T_PLUS}, Token{T_NAME, std::string{"x"}}};
    peg::Context ctx2{cut_short};
    TokSumActions<peg::Context<Token>> actions2{&ctx2};
    auto one = TokSum::parse(ctx2, actions2);
    REQUIRE(one.has_value());
    CHECK(*one == 1);
    CHECK(ctx2.mark() == 1);
}

struct PEG_GRAMMAR(TokConsume)
{
    RULE(root) { return tok(tok_id(T_NAME)) >> tok(tok_id(T_PLUS)) >> tok(tok_id(T_NAME)) >> eof; };
    PEG_START(root);
};

struct TokConsumeActions
{
    int* calls = nullptr;

    struct R
    {
        using result_type = std::string;
        int* calls;
        std::string operator()(peg::Span, Token left, Token, Token right) const
        {
            ++*calls;
            return std::get<std::string>(std::move(left.payload)) + "+" +
                   std::get<std::string>(std::move(right.payload));
        }
    };
    R reducer(TokConsume::root_tag) { return {calls}; }
};

TEST_CASE("token: typed Reducers read values without moving from the input")
{
    for (int policy = 0; policy < 2; ++policy) {
        std::vector<Token> tokens{
            Token{T_NAME, std::string{"left"}}, Token{T_PLUS}, Token{T_NAME, std::string{"right"}}};
        peg::Context ctx{tokens};
        int calls = 0;
        TokConsumeActions actions{&calls};
        auto value = TokConsume::parse(ctx, actions);
        REQUIRE(value.has_value());
        CHECK(*value == "left+right");
        CHECK(calls == 1);
        CHECK(std::get<std::string>(tokens[0].payload) == "left");
        CHECK(std::get<std::string>(tokens[2].payload) == "right");

        ctx.reset(0);
        auto sealed0 = TokConsume::parse(ctx);
        REQUIRE(static_cast<bool>(sealed0));
        CHECK(sealed0.reduce(actions) == "left+right");
        CHECK(calls == 2);
    }

    std::vector<Token> incomplete{Token{T_NAME, std::string{"left"}}, Token{T_PLUS}};
    peg::Context ctx{incomplete};
    int calls = 0;
    TokConsumeActions actions{&calls};
    const auto value = TokConsume::parse(ctx, actions);
    CHECK_FALSE(value.has_value());
    CHECK(calls == 0); // recognition failed: Reducer never ran
    CHECK(std::get<std::string>(incomplete[0].payload) == "left");
}

TEST_CASE("token: a failure names the rule and the token that was expected")
{
    const std::vector<Token> tokens{Token{T_NAME, std::string{"x"}}};
    peg::Context ctx{tokens};
    CHECK_FALSE(TokSum::recognize(TokSum::sum, ctx));
    auto diag = ctx.take_error();
    REQUIRE(diag.has_value());
    CHECK(diag->position() == 0);
    bool names_rule = false;
    bool names_token = false;
    for (const peg::ExpectedItem& item : diag->expected()) {
        names_rule =
            names_rule || (item.kind == peg::ExpectedKind::RuleName && item.text == "number");
        names_token =
            names_token || (item.kind == peg::ExpectedKind::Literal && item.text == "<token>");
    }
    CHECK(names_rule);
    CHECK(names_token);
}

// Explicit whitespace rule in the grammar instead of an implicit skipper.
struct PEG_GRAMMAR(TokExplicitWs)
{
    RULE(ws) { return *tok_id(T_WS); };
    RULE(number, long long) { return tok_id(T_NUM); };
    RULE(sum, long long) { return ws >> number >> *(ws >> tok_id(T_PLUS) >> ws >> number); };
    PEG_START(sum);
};

template<class Ctx>
struct TokWsActions
{
    Ctx* input;

    struct NumR
    {
        using result_type = long long;
        const Ctx* input;
        long long operator()(peg::Span sp) const { return number_value(*input, sp); }
    };
    struct SumR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long first, std::vector<long long> rest) const
        {
            for (long long v : rest) {
                first += v;
            }
            return first;
        }
    };

    NumR reducer(TokExplicitWs::number_tag) { return {input}; }
    SumR reducer(TokExplicitWs::sum_tag) { return {}; }
};

TEST_CASE("token: explicit ws rule skips whitespace tokens where written")
{
    const std::vector<Token> tokens{Token{T_WS},
                                    num(1),
                                    Token{T_WS},
                                    Token{T_PLUS},
                                    Token{T_WS},
                                    Token{T_WS},
                                    num(2),
                                    Token{T_PLUS},
                                    num(3),
                                    Token{T_WS}};
    peg::Context ctx{tokens};
    TokWsActions<peg::Context<Token>> actions{&ctx};
    auto sum = TokExplicitWs::parse(ctx, actions);
    REQUIRE(sum.has_value());
    CHECK(*sum == 6);
    CHECK(ctx.mark() == 9); // leading and inner ws consumed, trailing WS kept

    const std::string dot = TokExplicitWs::to_dot();
    CHECK(dot.find("\"sum\" -> \"ws\";\n") != std::string::npos);
    CHECK(dot.find("style=dashed") == std::string::npos);
}

// Match number tokens via tok(tok_is(...)) yielding Token values, plus a predicate rule.
struct PEG_GRAMMAR(TokLeaf)
{
    RULE(number, long long) { return tok(tok_id(T_NUM)); };
    RULE(sum, long long) { return number >> *(tok_id(T_PLUS) >> number); };
    RULE(rest) { return +pred(not_eof) >> tok_id(T_EOF); };
    PEG_START(sum);
};

struct TokLeafActions
{
    struct NumR
    {
        using result_type = long long;
        long long operator()(peg::Span, Token t) const { return std::get<long long>(t.payload); }
    };
    struct SumR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long first, std::vector<long long> rest) const
        {
            for (long long v : rest) {
                first += v;
            }
            return first;
        }
    };
    NumR reducer(TokLeaf::number_tag) { return {}; }
    SumR reducer(TokLeaf::sum_tag) { return {}; }
};

TEST_CASE("token: tok(...) leaf yields the Token value to a typed Reducer")
{
    const std::vector<Token> tokens{num(4), Token{T_PLUS}, num(5), Token{T_PLUS}, num(6)};
    peg::Context ctx{tokens};
    TokLeafActions actions;
    auto sum = TokLeaf::parse(ctx, actions);
    REQUIRE(sum.has_value());
    CHECK(*sum == 15);
    CHECK(ctx.ended());

    const std::vector<Token> rest{Token{T_NAME, std::string{"a"}}, num(3), Token{T_EOF}};
    peg::Context ctx2{rest};
    CHECK(TokLeaf::recognize(TokLeaf::rest, ctx2));
    CHECK(ctx2.ended());
}

struct PEG_GRAMMAR(TokLr)
{
    RULE(number, long long) { return tok_id(T_NUM); };
    RULE(more, long long) { return sum >> tok_id(T_PLUS) >> number; };
    RULE(sum, long long) { return more | number; };
    PEG_START(sum);
};

template<class Ctx>
struct TokLrActionsFor
{
    Ctx* input;

    struct NumR
    {
        using result_type = long long;
        const Ctx* input;
        long long operator()(peg::Span sp) const { return number_value(*input, sp); }
    };
    struct MoreR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long l, long long r) const { return l + r; }
    };

    NumR reducer(TokLr::number_tag) { return {input}; }
    MoreR reducer(TokLr::more_tag) { return {}; }
};

TEST_CASE("token: a token stream with left recursion folds to a value")
{
    for (std::size_t n : {std::size_t{1}, std::size_t{2}, std::size_t{7}}) {
        std::vector<Token> tokens;
        for (std::size_t i = 0; i < n; ++i) {
            if (i > 0) {
                tokens.push_back(Token{T_PLUS});
            }
            tokens.push_back(num(static_cast<long long>(i) + 1));
        }
        peg::Context ctx{tokens};
        TokLrActionsFor<peg::Context<Token>> actions{&ctx};
        auto sum = TokLr::parse(ctx, actions);
        REQUIRE(sum.has_value());
        CHECK(*sum == static_cast<long long>(n) * (static_cast<long long>(n) + 1) / 2);
        CHECK(ctx.ended());
    }
}

constexpr auto named_num()
{
    return peg::tok_is<Token, int>{T_NUM, "a number"};
}

struct PEG_GRAMMAR(TokNamed)
{
    RULE(number, long long) { return named_num(); };
    RULE(sum, long long) { return number >> *(tok_id(T_PLUS) >> number); };
    RULE(whole) { return sum >> eof; };
    PEG_START(sum);
};

namespace
{
bool expects(const std::optional<peg::Diagnostic>& diag, const char* text)
{
    if (!diag.has_value()) {
        return false;
    }
    for (const peg::ExpectedItem& item : diag->expected()) {
        if (item.kind == peg::ExpectedKind::Literal && item.text == text) {
            return true;
        }
    }
    return false;
}

struct PlainTok
{
    int id;
    friend bool operator==(const PlainTok&, const PlainTok&) = default;
};

namespace hooked
{
struct Tok
{
    int id;
    friend bool operator==(const Tok&, const Tok&) = default;
};

inline std::string to_display(const Tok& t)
{
    return t.id == 1 ? "number" : "?";
}
} // namespace hooked

struct PEG_GRAMMAR(TokPlain)
{
    RULE(two) { return ch(PlainTok{1}) >> ch(PlainTok{1}); };
    PEG_START(two);
};

struct PEG_GRAMMAR(TokHooked)
{
    RULE(two) { return ch(hooked::Tok{1}) >> ch(hooked::Tok{1}); };
    PEG_START(two);
};
} // namespace

TEST_CASE("token: a tok_is leaf names its token when it is given a name")
{
    {
        const std::vector<Token> tokens{Token{T_NAME, std::string{"x"}}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokNamed::recognize(TokNamed::sum, ctx));
        const auto diag = ctx.take_error();
        CHECK(expects(diag, "<a number>"));
        CHECK_FALSE(expects(diag, "<token>"));
    }
    {
        const std::vector<Token> tokens{num(1), Token{T_NAME, std::string{"x"}}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokNamed::recognize(TokNamed::whole, ctx));
        const auto diag = ctx.take_error();
        REQUIRE(diag.has_value());
        CHECK(diag->position() == 1);
        CHECK(expects(diag, "<token>"));
        CHECK_FALSE(expects(diag, "<a number>"));
    }
}

TEST_CASE("token: a token matched by value is shown through to_display, else it is <token>")
{
    {
        const std::vector<PlainTok> tokens{PlainTok{2}, PlainTok{1}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokPlain::recognize(ctx));
        CHECK(expects(ctx.take_error(), "<token>"));
    }
    {
        const std::vector<hooked::Tok> tokens{hooked::Tok{2}, hooked::Tok{1}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokHooked::recognize(ctx));
        CHECK(expects(ctx.take_error(), "<number>"));
    }
}
