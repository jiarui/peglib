// Token-level grammars: a Context over a lexer's token type instead of
// characters, ported from v1's token_char_test.cpp.
//
// A token with a payload (a string here) is not a literal type, so no leaf
// can carry one by value: tokens are matched by id (tok_is, or a predicate
// over the token), and an action reads the payload through ctx.at(). The
// expression protocol is open, though: the last cases add a leaf of our own
// that matches a token and yields its value.
#include "doctest.h"

#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

#include "support.hpp"
#include "peglib/capture.h"

// A lexer token: an id, and a payload that makes it neither trivially
// copyable nor literal.
struct Token
{
    // GCC's -Wextra (missing-field-initializers) wants every aggregate
    // member spelled out, so the two shapes a test writes are constructors.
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

// A project wraps tok_is for its own token type; rule bodies use it bare.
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

struct PEG_GRAMMAR(TokSum, long long)
{
    RULE(number) { return tok_id(T_NUM); };
    ACT(number) = [](auto& c, peg::Span sp) -> long long {
        return number_value(c, sp);
    };
    RULE(sum) { return number >> *(tok_id(T_PLUS) >> number); };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest) {
            first += v;
        }
        return first;
    };
    PEG_START(sum);
};

TEST_CASE("token: a token stream folds to a value, payloads read through ctx.at")
{
    const std::vector<Token> tokens{num(1), Token{T_PLUS}, num(2), Token{T_PLUS}, num(20)};
    peg::Context ctx{tokens};
    static_assert(std::is_same_v<decltype(ctx.current()), const Token&>);
    static_assert(std::is_same_v<decltype(ctx.at(0)), const Token&>);
    CHECK(&ctx.current() == &tokens.front());
    CHECK(&ctx.at(1) == &tokens[1]);
    auto sum = TokSum::parse_ast(ctx);
    static_assert(std::is_same_v<decltype(sum), std::optional<long long>>);
    REQUIRE(sum.has_value());
    CHECK(*sum == 23);
    CHECK(ctx.ended());

    // A partial match stops where the stream stops fitting.
    const std::vector<Token> cut_short{num(1), Token{T_PLUS}, Token{T_NAME, std::string{"x"}}};
    peg::Context ctx2{cut_short};
    auto one = TokSum::parse_ast(ctx2);
    REQUIRE(one.has_value());
    CHECK(*one == 1);
    CHECK(ctx2.mark() == 1);
}

struct PEG_GRAMMAR(TokConsume, std::string)
{
    RULE(root)
    {
        return tok(tok_id(T_NAME)) >> tok(tok_id(T_PLUS)) >> tok(tok_id(T_NAME)) >> eof;
    };
    ACT(root) = [](Token left, Token, Token right) -> std::string {
        return std::get<std::string>(std::move(left.payload)) + "+" +
               std::get<std::string>(std::move(right.payload));
    };
    PEG_START(root);
};

TEST_CASE("token: consuming fold moves values only after successful recognition")
{
    for (bool capture : {false, true}) {
        for (bool consume : {false, true}) {
            std::vector<Token> tokens{Token{T_NAME, std::string{"left"}},
                                      Token{T_PLUS},
                                      Token{T_NAME, std::string{"right"}}};
            peg::Context ctx{tokens};
            auto value = capture ? (consume ? TokConsume::parse_ast_capture_consuming(ctx)
                                            : TokConsume::parse_ast_capture(ctx))
                                 : (consume ? TokConsume::parse_ast_consuming(ctx)
                                            : TokConsume::parse_ast(ctx));
            REQUIRE(value.has_value());
            CHECK(*value == "left+right");
            const std::string expected_left = consume ? "" : "left";
            const std::string expected_right = consume ? "" : "right";
            CHECK(std::get<std::string>(tokens[0].payload) == expected_left);
            CHECK(std::get<std::string>(tokens[2].payload) == expected_right);
        }

        std::vector<Token> incomplete{Token{T_NAME, std::string{"left"}}, Token{T_PLUS}};
        peg::Context ctx{incomplete};
        const auto value = capture ? TokConsume::parse_ast_capture_consuming(ctx)
                                   : TokConsume::parse_ast_consuming(ctx);
        CHECK_FALSE(value.has_value());
        CHECK(std::get<std::string>(incomplete[0].payload) == "left");
    }
}

TEST_CASE("token: consuming fold refuses const or paged input")
{
    const std::vector<Token> tokens{Token{T_NAME, std::string{"left"}},
                                    Token{T_PLUS},
                                    Token{T_NAME, std::string{"right"}}};
    peg::Context ctx{tokens};
    CHECK_THROWS_AS((void)TokConsume::parse_ast_capture_consuming(ctx), std::invalid_argument);
    CHECK(std::get<std::string>(tokens[0].payload) == "left");
}

TEST_CASE("token: a failure names the rule and the token that was expected")
{
    const std::vector<Token> tokens{Token{T_NAME, std::string{"x"}}};
    peg::Context ctx{tokens};
    CHECK_FALSE(TokSum::parse(TokSum::sum, ctx));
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
    CHECK(ctx.diagnostics().empty()); // a plain failure leaves no recovery diagnostic
}

// A skipper over the stream: whitespace tokens, which no rule names.
struct PEG_GRAMMAR(TokSkip, long long)
{
    RULE(number) { return tok_id(T_NUM); };
    ACT(number) = [](auto& c, peg::Span sp) -> long long {
        return number_value(c, sp);
    };
    RULE(sum) { return number >> *(tok_id(T_PLUS) >> number); };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest) {
            first += v;
        }
        return first;
    };
    RULE(ws) { return *tok_id(T_WS); };
    PEG_SKIPPER(ws);
    PEG_START(sum);
};

TEST_CASE("token: a skipper skips whitespace tokens between the others")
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
    auto sum = TokSkip::parse_ast(ctx);
    REQUIRE(sum.has_value());
    CHECK(*sum == 6);
    CHECK(ctx.mark() == 9); // leading and inner ws skipped, the trailing one kept

    const std::string dot = TokSkip::to_dot();
    CHECK(dot.find("\"sum\" -> \"ws\" [style=dashed];\n") != std::string::npos);
}

constexpr auto positional_result = peg::detail::ParseResult{true, nullptr, true};
static_assert(sizeof(positional_result) == 2 * sizeof(void*));
static_assert(positional_result.success && positional_result.aborted &&
              positional_result.node == nullptr);

// A leaf of our own, written against the expression protocol (leaves.h): a
// number token that yields its value. `parse` is the structure; `fold` is
// what the node yields.
struct NumTok
{
    using is_peg = void;

    template<class Ctx>
    using result_type = long long;
    template<class Ctx>
    static constexpr bool produces_node = true;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended() && ctx.current().id == T_NUM) {
            const std::size_t start = ctx.mark();
            ctx.next();
            auto* node = ctx.make_node();
            node->start = start;
            node->end = ctx.mark();
            return {true, node};
        }
        peg::detail::record_name(ctx, "number");
        return {false, nullptr};
    }

    template<class Ctx>
    static long long fold(Ctx& ctx, const peg::TreeNode* node)
    {
        return std::get<long long>(ctx.at(node->start).payload);
    }
};
inline constexpr NumTok num_tok{};

struct PEG_GRAMMAR(TokLeaf, long long)
{
    RULE(sum) { return num_tok >> *(tok_id(T_PLUS) >> num_tok); };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest) {
            first += v;
        }
        return first;
    };
    RULE(rest) { return +pred(not_eof) >> tok_id(T_EOF); };
    PEG_START(sum);
};

TEST_CASE("token: a leaf of our own matches a token and yields its value")
{
    const std::vector<Token> tokens{num(4), Token{T_PLUS}, num(5), Token{T_PLUS}, num(6)};
    peg::Context ctx{tokens};
    auto sum = TokLeaf::parse_ast(ctx);
    REQUIRE(sum.has_value());
    CHECK(*sum == 15);
    CHECK(ctx.ended());

    // A predicate leaf over tokens: everything up to the end marker.
    const std::vector<Token> rest{Token{T_NAME, std::string{"a"}}, num(3), Token{T_EOF}};
    peg::Context ctx2{rest};
    CHECK(TokLeaf::parse(TokLeaf::rest, ctx2));
    CHECK(ctx2.ended());
}

// sum = sum '+' number | number, over tokens. The left-recursive branch is a
// rule of its own.
struct PEG_GRAMMAR(TokLr, long long)
{
    RULE(number) { return tok_id(T_NUM); };
    ACT(number) = [](auto& c, peg::Span sp) -> long long {
        return number_value(c, sp);
    };
    RULE(more) { return sum >> tok_id(T_PLUS) >> number; };
    ACT(more) = [](auto&, peg::Span, long long l, long long r) -> long long {
        return l + r;
    };
    RULE(sum) { return more | number; };
    PEG_START(sum);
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
        auto sum = TokLr::parse_ast(ctx);
        REQUIRE(sum.has_value());
        CHECK(*sum == static_cast<long long>(n) * (static_cast<long long>(n) + 1) / 2);
        CHECK(ctx.ended());
    }
}

// ---------------------------------------------------------------------------
// What a failure says about a token. A tok_is leaf is <token> without a name
// (the case above) and the name it was given otherwise. A token matched by
// value (ch<Token>) is shown through the to_display hook, in angle brackets;
// without the hook it is <token>.
// ---------------------------------------------------------------------------
constexpr auto named_num()
{
    return peg::tok_is<Token, int>{T_NUM, "a number"};
}

struct PEG_GRAMMAR(TokNamed, long long)
{
    RULE(number) { return named_num(); };
    ACT(number) = [](auto& c, peg::Span sp) -> long long {
        return number_value(c, sp);
    };
    RULE(sum) { return number >> *(tok_id(T_PLUS) >> number); };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest) {
            first += v;
        }
        return first;
    };
    RULE(whole) { return sum >> eof; };
    PEG_START(sum);
};

namespace
{
// Whether the diagnostic names `text` among the literals it expected.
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
} // namespace

TEST_CASE("token: a tok_is leaf names its token when it is given a name")
{
    {
        // A number is expected where a NAME is: the leaf says which.
        const std::vector<Token> tokens{Token{T_NAME, std::string{"x"}}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokNamed::parse(ctx));
        const auto diag = ctx.take_error();
        CHECK(expects(diag, "<a number>"));
        CHECK_FALSE(expects(diag, "<token>"));
    }
    {
        // The '+' has no name: it is still <token>.
        const std::vector<Token> tokens{num(1), Token{T_NAME, std::string{"x"}}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokNamed::parse(TokNamed::whole, ctx));
        const auto diag = ctx.take_error();
        REQUIRE(diag.has_value());
        CHECK(diag->position() == 1);
        CHECK(expects(diag, "<token>"));
        CHECK_FALSE(expects(diag, "<a number>"));
    }
}

namespace
{
// Two token types to match by value: one with the hook, one without.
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

// How a token is shown in a diagnostic.
inline std::string to_display(const Tok& t)
{
    return t.id == 1 ? "number" : "?";
}
} // namespace hooked

struct PEG_GRAMMAR(TokPlain, void)
{
    RULE(two) { return ch(PlainTok{1}) >> ch(PlainTok{1}); };
    PEG_START(two);
};

struct PEG_GRAMMAR(TokHooked, void)
{
    RULE(two) { return ch(hooked::Tok{1}) >> ch(hooked::Tok{1}); };
    PEG_START(two);
};
} // namespace

TEST_CASE("token: a token matched by value is shown through to_display, else it is <token>")
{
    {
        const std::vector<PlainTok> tokens{PlainTok{2}, PlainTok{1}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokPlain::parse(ctx));
        CHECK(expects(ctx.take_error(), "<token>"));
    }
    {
        const std::vector<hooked::Tok> tokens{hooked::Tok{2}, hooked::Tok{1}};
        peg::Context ctx{tokens};
        CHECK_FALSE(TokHooked::parse(ctx));
        CHECK(expects(ctx.take_error(), "<number>"));
    }
}
