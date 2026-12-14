#include "doctest.h"

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "support.hpp"

namespace
{

struct Shape
{
    int first = 0;
    std::vector<int> rest;
    std::optional<int> last;
    friend bool operator==(const Shape&, const Shape&) = default;
};

struct PEG_GRAMMAR(CaptureShapes, Shape)
{
    RULE(number, int) { return lexeme(+tok(digit)); };
    ACT(number) = [](auto&, peg::Span, std::vector<char> digits) -> int {
        int value = 0;
        for (char element : digits) {
            value = value * 10 + element - '0';
        }
        return value;
    };
    RULE(root) {
        return number >> *(ch(',') >> number) >> -(ch(';') >> number) >> eof;
    };
    ACT(root) = [](auto&, peg::Span, int first, std::vector<int> rest,
                   std::optional<int> last) -> Shape {
        return {first, std::move(rest), last};
    };
    RULE(branch, char) { return (ch('a') >> tok('b')) | tok('c'); };
    RULE(span, peg::Span) { return tok_lit("let"); };
    RULE(exactly, std::vector<int>) { return 3 * (number >> -ch(',')); };
    RULE(guarded, int) { return &digit >> number >> !alpha; };
    RULE(maybe, std::optional<int>) { return -number; };
    RULE(none, std::vector<int>) { return 0 * number; };
    RULE(negative, char) { return !digit >> tok(alpha); };
    RULE(fails, int) { return number >> ch('!') >> eof; };
    PEG_START(root);
};

TEST_CASE("capture: tuple, vector, optional and spans agree with the tree executor")
{
    const std::string input{"12,3,45;6"};
    peg::Context ordinary{input};
    peg::Context capture{input};
    const auto expected = CaptureShapes::parse_ast(ordinary);
    CHECK(ordinary.mark() == input.size());
    const auto actual = CaptureShapes::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == *expected);
    CHECK(actual->first == 12);
    CHECK(actual->rest == std::vector<int>{3, 45});
    CHECK(actual->last == 6);
    CHECK(capture.mark() == ordinary.mark());
    CHECK(capture.node_count() == 0);
    CHECK(capture.memo_count() == 0);
}

TEST_CASE("capture: alternation rolls back a partial branch")
{
    for (const auto [input, expected] : {std::pair{"ab", 'b'}, std::pair{"c", 'c'}}) {
        const std::string text{input};
        peg::Context ctx{text};
        const auto result = CaptureShapes::parse_ast_capture(CaptureShapes::branch, ctx);
        REQUIRE(result.has_value());
        CHECK(*result == expected);
        CHECK(ctx.mark() == text.size());
        CHECK(ctx.node_count() == 0);
    }
}

TEST_CASE("capture: built-in value leaves, bounded repetition and predicates")
{
    {
        const std::string input{"let"};
        peg::Context ctx{input};
        const auto result = CaptureShapes::parse_ast_capture(CaptureShapes::span, ctx);
        REQUIRE(result.has_value());
        CHECK(result->start == 0);
        CHECK(result->end == 3);
    }
    {
        const std::string input{"1,23,456"};
        peg::Context ctx{input};
        const auto result = CaptureShapes::parse_ast_capture(CaptureShapes::exactly, ctx);
        REQUIRE(result.has_value());
        CHECK(*result == std::vector<int>{1, 23, 456});
    }
    {
        const std::string input{"123;"};
        peg::Context ctx{input};
        const auto result = CaptureShapes::parse_ast_capture(CaptureShapes::guarded, ctx);
        REQUIRE(result.has_value());
        CHECK(*result == 123);
        CHECK(ctx.mark() == 3);
    }
    {
        const std::string input;
        peg::Context ctx{input};
        const auto maybe = CaptureShapes::parse_ast_capture(CaptureShapes::maybe, ctx);
        REQUIRE(maybe.has_value());
        CHECK_FALSE(maybe->has_value());
        ctx.reset(0);
        const auto none = CaptureShapes::parse_ast_capture(CaptureShapes::none, ctx);
        REQUIRE(none.has_value());
        CHECK(none->empty());
    }
    {
        const std::string input{"x"};
        peg::Context ctx{input};
        const auto result = CaptureShapes::parse_ast_capture(CaptureShapes::negative, ctx);
        REQUIRE(result.has_value());
        CHECK(*result == 'x');
        CHECK(ctx.mark() == 1);
    }
}

struct PEG_GRAMMAR(CaptureMatcher, int)
{
    RULE(value) {
        return matcher([](auto& ctx, peg::Span sp) -> std::optional<peg::Span> {
            ++ctx.user();
            if (ctx.ended() || ctx.at(sp.start) != 'x') {
                return std::nullopt;
            }
            return peg::Span{sp.start, sp.start + 1};
        });
    };
    ACT(value) = [](auto&, peg::Span, peg::Span token) -> int {
        return static_cast<int>(token.end - token.start);
    };
    RULE(root) { return (value >> ch('!')) | value; };
    PEG_START(root);
};

TEST_CASE("capture: a matcher can be retried after its capture is rolled back")
{
    for (bool use_capture : {false, true}) {
        const std::string input{"x"};
        peg::Context<char, int> ctx{input, 0};
        const auto result = use_capture ? CaptureMatcher::parse_ast_capture(ctx)
                                        : CaptureMatcher::parse_ast(ctx);
        REQUIRE(result.has_value());
        CHECK(*result == 1);
        CHECK(ctx.user() == (use_capture ? 2 : 1));
        CHECK((use_capture ? ctx.node_count() == 0 : ctx.node_count() != 0));
    }
}

TEST_CASE("capture: a failed parse retains furthest-failure diagnostics")
{
    const std::string input{"12,3?"};
    peg::Context ordinary{input};
    peg::Context capture{input};
    CHECK_FALSE(CaptureShapes::parse_ast(ordinary).has_value());
    CHECK_FALSE(CaptureShapes::parse_ast_capture(capture).has_value());
    CHECK(capture.mark() == ordinary.mark());
    CHECK(capture.furthest_failure_pos() == ordinary.furthest_failure_pos());
    REQUIRE(capture.has_error());
    CHECK_FALSE(capture.expected().empty());
    CHECK(capture.node_count() == 0);
    CHECK(capture.memo_count() == 0);
}

TEST_CASE("capture: diag_single preserves the AST and one failure expectation")
{
    const std::string valid{"12,3,45;6"};
    peg::Context<char, void, peg::diag_single> ctx{valid};
    const auto ast = CaptureShapes::parse_ast_capture(ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->first == 12);
    CHECK(ast->rest == std::vector<int>{3, 45});
    CHECK(ast->last == 6);
    CHECK(ctx.node_count() == 0);
    CHECK(ctx.memo_count() == 0);

    const std::string invalid{"12,3?"};
    peg::Context<char, void, peg::diag_single> failed{invalid};
    CHECK_FALSE(CaptureShapes::parse_ast_capture(failed).has_value());
    const auto error = failed.take_error();
    REQUIRE(error.has_value());
    CHECK(error->position() == invalid.size() - 1);
    CHECK(error->expected().size() == 1);
}

struct MoveNode
{
    int value = 0;
    std::unique_ptr<MoveNode> child;
};

struct PEG_GRAMMAR(CaptureMoves, MoveNode)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> MoveNode {
        return {digit - '0', nullptr};
    };
    RULE(root) { return number >> +(ch('+') >> number); };
    ACT(root) = [](auto&, peg::Span, MoveNode first, std::vector<MoveNode> rest) -> MoveNode {
        int total = first.value;
        for (const auto& item : rest) {
            total += item.value;
        }
        return {total, std::make_unique<MoveNode>(std::move(first))};
    };
    PEG_START(root);
};

TEST_CASE("capture: move-only values compose through the fold")
{
    const std::string input{"1+2+3"};
    peg::Context ordinary{input};
    peg::Context capture{input};
    auto expected = CaptureMoves::parse_ast(ordinary);
    REQUIRE(ordinary.mark() == input.size());
    auto actual = CaptureMoves::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(actual->value == expected->value);
    REQUIRE(actual->child != nullptr);
    REQUIRE(expected->child != nullptr);
    CHECK(actual->value == 6);
    CHECK(actual->child->value == expected->child->value);
    CHECK(actual->child->value == 1);
}

struct Events
{
    std::vector<char> actions;
    int throws = 0;
};

struct PEG_GRAMMAR(CaptureActions, int)
{
    RULE(leaf) { return tok('a'); };
    ACT(leaf) = [](auto& ctx, peg::Span, char value) -> int {
        ctx.user().actions.push_back(value);
        return 1;
    };
    RULE(pair) { return leaf >> leaf; };
    ACT(pair) = [](auto& ctx, peg::Span, int left, int right) -> int {
        ctx.user().actions.push_back('p');
        return left + right;
    };
    RULE(root) { return (pair >> ch('x')) | pair; };
    ACT(root) = [](auto& ctx, peg::Span, int value) -> int {
        ctx.user().actions.push_back('r');
        return value + 1;
    };
    RULE(committed) { return commit(leaf >> cut >> ch('x')) | leaf; };
    RULE(throwing) { return leaf; };
    ACT(throwing) = [](auto& ctx, peg::Span, int) -> int {
        ++ctx.user().throws;
        throw std::runtime_error{"capture action"};
    };
    PEG_START(root);
};

TEST_CASE("capture: only the final path runs actions, in post-order")
{
    for (bool use_capture : {false, true}) {
        const std::string input{"aa"};
        peg::Context<char, Events> ctx{input, Events{}};
        const auto result = use_capture ? CaptureActions::parse_ast_capture(ctx)
                                        : CaptureActions::parse_ast(ctx);
        REQUIRE(result.has_value());
        CHECK(*result == 3);
        CHECK(ctx.user().actions == std::vector<char>{'a', 'a', 'p', 'r'});
    }
}

TEST_CASE("capture: cut and failed parsing run no action")
{
    for (const auto input : {std::string{"a"}, std::string{"aa"}}) {
        peg::Context<char, Events> ordinary{input, Events{}};
        peg::Context<char, Events> capture{input, Events{}};
        const auto expected = CaptureActions::parse_ast(CaptureActions::committed, ordinary);
        const auto actual = CaptureActions::parse_ast_capture(CaptureActions::committed, capture);
        CHECK(actual.has_value() == expected.has_value());
        CHECK(capture.user().actions.empty());
        CHECK(capture.mark() == ordinary.mark());
        REQUIRE(capture.has_error());
        CHECK(capture.furthest_failure_pos() == ordinary.furthest_failure_pos());
    }
}

TEST_CASE("capture: an action exception unwinds the execution frames")
{
    const std::string input{"a"};
    peg::Context<char, Events> ctx{input, Events{}};
    CHECK_THROWS_AS(static_cast<void>(CaptureActions::parse_ast_capture(CaptureActions::throwing, ctx)),
                    const std::runtime_error&);
    CHECK(ctx.user().throws == 1);
    CHECK(ctx.memo_count() == 0);
    ctx.reset(0);
    CHECK_THROWS_AS(static_cast<void>(CaptureActions::parse_ast_capture(CaptureActions::throwing, ctx)),
                    const std::runtime_error&);
    CHECK(ctx.user().throws == 2);
}

struct PEG_GRAMMAR(CaptureLeftRecursive, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> int { return digit - '0'; };
    RULE(more) { return lexeme(root >> ch('+') >> number); };
    ACT(more) = [](auto&, peg::Span, int left, int right) -> int { return left + right; };
    RULE(root) { return more | number; };
    PEG_START(root);
};

TEST_CASE("capture: left recursion is rejected instead of recursing indefinitely")
{
    const std::string input{"1+2"};
    peg::Context ctx{input};
    CHECK_THROWS_AS(static_cast<void>(CaptureLeftRecursive::parse_ast_capture(ctx)),
                    const std::logic_error&);
}

} // namespace
