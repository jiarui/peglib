#include "doctest.h"

#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "support.hpp"

namespace
{

template<class G, class Tag, class Ctx>
std::pair<bool, std::size_t> recognize_without_captures(Ctx& input)
{
    peg::detail::CaptureContext<Ctx> capture{input};
    const auto result = peg::detail::run_capture<G, Tag>(capture);
    return {result.success, capture.log.size()};
}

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

TEST_CASE("capture: recognition-only mode preserves results and diagnostics without records")
{
    for (const std::string input : {std::string{"12,3,45;6"}, std::string{"12,;"}}) {
        peg::Context ordinary{input};
        peg::detail::CaptureRecognitionContext<peg::Context<char>> recognition{input};
        const bool expected = CaptureShapes::parse(ordinary);
        const auto [actual, records] =
            recognize_without_captures<CaptureShapes, CaptureShapes::root_tag>(recognition);
        CHECK(actual == expected);
        CHECK(records == 0);
        CHECK(recognition.mark() == ordinary.mark());
        CHECK(recognition.node_count() == 0);
        CHECK(recognition.memo_count() == 0);
        const auto reference = ordinary.take_error();
        const auto error = recognition.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference.has_value()) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    }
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

TEST_CASE("capture: FIRST dispatch preserves diagnostics and ordered fallback")
{
    for (const std::string input : {std::string{"c"}, std::string{"x"}, std::string{"a"}}) {
        peg::Context<char, void, peg::diag_full> ordinary{input};
        peg::Context<char, void, peg::diag_full> capture{input};
        const auto expected = CaptureShapes::parse_ast(CaptureShapes::branch, ordinary);
        const auto actual = CaptureShapes::parse_ast_capture(CaptureShapes::branch, capture);
        CHECK(actual.has_value() == expected.has_value());
        CHECK(capture.mark() == ordinary.mark());
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference.has_value()) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    }
}

struct PEG_GRAMMAR(CaptureDenseChoice, char)
{
    RULE(root) {
        return (lit("ab") >> tok('!')) | (ch('a') >> tok('?')) | tok('b') | tok('c') | tok('d');
    };
    RULE(unknown) {
        return tok('a') | (pred([](char c) { return c == 'x'; }) >> tok(any)) | tok('b') |
               tok('c') | tok('d');
    };
    RULE(nullable) {
        return (*digit >> ch('.') >> tok('!')) | tok('a') | tok('b') | tok('c') | tok('d');
    };
    RULE(wide) {
        return tok('0') | tok('1') | tok('2') | tok('3') | tok('4') | tok('5') | tok('6') |
               tok('7') | tok('8') | tok('9') | tok('a') | tok('b') | tok('c') | tok('d') |
               tok('e') | tok('f') | tok('g') | tok('h') | tok('i') | tok('j') | tok('k') |
               tok('l') | tok('m') | tok('n') | tok('o') | tok('p') | tok('q') | tok('r') |
               tok('s') | tok('t') | tok('u') | tok('v') | tok('w') | tok('x') | tok('y') |
               tok('z');
    };
    PEG_START(root);
};

struct CaptureChoiceToken
{
    int id = 0;
    friend bool operator==(const CaptureChoiceToken&, const CaptureChoiceToken&) = default;
};

struct PEG_GRAMMAR(CaptureTokenChoice, CaptureChoiceToken)
{
    static constexpr auto id(int value) { return peg::tok_is<CaptureChoiceToken, int>{value}; }
    RULE(root) {
        return (id(256) >> id(1) >> tok(id(10))) | (id(256) >> tok(id(11))) | tok(id(300)) |
               tok(id(301)) | tok(id(302));
    };
    RULE(low) {
        return tok(id(300)) | tok(id(301)) | tok(id(302)) | tok(id(303)) | tok(id(304));
    };
    RULE(high) {
        return tok(id(400)) | tok(id(401)) | tok(id(402)) | tok(id(403)) | tok(id(404));
    };
    PEG_START(root);
};

using CaptureDenseRootBody =
    peg::detail::bind_t<CaptureDenseChoice,
                        decltype(CaptureDenseChoice::root_tag::body<CaptureDenseChoice>()),
                        true>;
using CaptureDenseNullableBody =
    peg::detail::bind_t<CaptureDenseChoice,
                        decltype(CaptureDenseChoice::nullable_tag::body<CaptureDenseChoice>()),
                        true>;
using CaptureDenseWideBody =
    peg::detail::bind_t<CaptureDenseChoice,
                        decltype(CaptureDenseChoice::wide_tag::body<CaptureDenseChoice>()),
                        true>;
using CaptureTokenRootBody =
    peg::detail::bind_t<CaptureTokenChoice,
                        decltype(CaptureTokenChoice::root_tag::body<CaptureTokenChoice>()),
                        true>;
using CaptureTokenHighBody =
    peg::detail::bind_t<CaptureTokenChoice,
                        decltype(CaptureTokenChoice::high_tag::body<CaptureTokenChoice>()),
                        true>;
static_assert(peg::detail::capture_choice_supported<CaptureDenseRootBody, peg::Context<char>>());
static_assert(
    peg::detail::capture_choice_supported<CaptureDenseNullableBody, peg::Context<char>>());
static_assert(peg::detail::capture_choice_supported<CaptureDenseWideBody, peg::Context<char>>());
static_assert(peg::detail::capture_choice_supported<CaptureTokenRootBody,
                                                    peg::Context<CaptureChoiceToken>>());
static_assert(peg::detail::capture_choice_supported<CaptureTokenHighBody,
                                                    peg::Context<CaptureChoiceToken>>());

TEST_CASE("capture: dense choice plans preserve ordered fallback and diagnostics")
{
    const auto check = []<class Diag>(auto rule, const std::string& input) {
        peg::Context<char, void, Diag> ordinary{input};
        peg::Context<char, void, Diag> capture{input};
        const auto expected = CaptureDenseChoice::parse_ast(rule, ordinary);
        const auto actual = CaptureDenseChoice::parse_ast_capture(rule, capture);
        REQUIRE(expected.has_value() == actual.has_value());
        if (expected) {
            CHECK(*actual == *expected);
        }
        CHECK(capture.mark() == ordinary.mark());
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    };
    for (const std::string input : {"ab!", "a?", "b", "c", "d", "a", "x", ""}) {
        check.operator()<peg::diag_full>(CaptureDenseChoice::root, input);
        check.operator()<peg::diag_single>(CaptureDenseChoice::root, input);
    }
    for (const std::string input : {"a", "x", "b", "c", "d", "y", ""}) {
        check.operator()<peg::diag_full>(CaptureDenseChoice::unknown, input);
        check.operator()<peg::diag_single>(CaptureDenseChoice::unknown, input);
    }
    for (const std::string input : {".!", "123.!", "a", "b", "x", "123a", ""}) {
        check.operator()<peg::diag_full>(CaptureDenseChoice::nullable, input);
        check.operator()<peg::diag_single>(CaptureDenseChoice::nullable, input);
    }
    for (const std::string input : {"0", "9", "a", "z", "!", ""}) {
        check.operator()<peg::diag_full>(CaptureDenseChoice::wide, input);
        check.operator()<peg::diag_single>(CaptureDenseChoice::wide, input);
    }
}

TEST_CASE("capture: Token choice plans use each bound rule's terminal values")
{
    const auto check = []<class Diag>(auto rule, const std::vector<CaptureChoiceToken>& input) {
        peg::Context<CaptureChoiceToken, void, Diag> ordinary{input};
        peg::Context<CaptureChoiceToken, void, Diag> capture{input};
        const auto expected = CaptureTokenChoice::parse_ast(rule, ordinary);
        const auto actual = CaptureTokenChoice::parse_ast_capture(rule, capture);
        REQUIRE(expected.has_value() == actual.has_value());
        if (expected) {
            CHECK(*actual == *expected);
        }
        CHECK(capture.mark() == ordinary.mark());
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    };
    const auto check_both = [&](auto rule, const std::vector<CaptureChoiceToken>& input) {
        check.operator()<peg::diag_full>(rule, input);
        check.operator()<peg::diag_single>(rule, input);
    };
    check_both(CaptureTokenChoice::root, {{256}, {1}, {10}});
    check_both(CaptureTokenChoice::root, {{256}, {11}});
    check_both(CaptureTokenChoice::root, {{300}});
    check_both(CaptureTokenChoice::root, {{301}});
    check_both(CaptureTokenChoice::root, {{302}});
    check_both(CaptureTokenChoice::root, {{299}});
    check_both(CaptureTokenChoice::root, {});
    check_both(CaptureTokenChoice::low, {{304}});
    check_both(CaptureTokenChoice::high, {{401}});
    check_both(CaptureTokenChoice::high, {{304}});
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

struct PEG_GRAMMAR(CaptureLoopFirst, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> int { return digit - '0'; };
    RULE(sum) { return number >> *((tok(ch('+')) | tok(ch('-'))) >> number); };
    ACT(sum) = [](auto&, peg::Span, int first, std::vector<std::tuple<char, int>> rest) -> int {
        int value = first;
        for (const auto& [op, rhs] : rest) {
            value = op == '+' ? value + rhs : value - rhs;
        }
        return value;
    };
    RULE(root) { return sum >> eof; };
    RULE(committed) { return commit(ch('+') >> cut >> number); };
    PEG_START(root);
};

using CaptureLoopNumber =
    peg::detail::bound_rule<CaptureLoopFirst, CaptureLoopFirst::number_tag, true>;
using CaptureLoopSuffix =
    peg::seq<true,
             peg::alt<peg::tok_t<peg::ch<char>>, peg::tok_t<peg::ch<char>>>,
             CaptureLoopNumber>;
static_assert(peg::detail::capture_repetition_first<CaptureLoopSuffix>::known);
static_assert(!peg::detail::capture_repetition_first<CaptureLoopSuffix>::nullable);
static_assert(!peg::detail::capture_requires_cut_scope<CaptureLoopNumber>::value);
static_assert(!peg::detail::capture_requires_cut_scope<CaptureLoopSuffix>::value);
static_assert(peg::detail::capture_requires_cut_scope<peg::star<true, peg::ch<char>>>::value);
static_assert(peg::detail::capture_requires_cut_scope<peg::plus<true, peg::ch<char>>>::value);
static_assert(peg::detail::capture_requires_cut_scope<peg::commit<peg::cut_t>>::value);
static_assert(peg::detail::capture_requires_cut_scope<
              peg::detail::bound_rule<CaptureLoopFirst, CaptureLoopFirst::committed_tag, true>>::value);

TEST_CASE("capture: repetition FIRST preserves results and diagnostics in both modes")
{
    const auto check = []<class Diag>(const std::string& input, std::optional<int> expected_value) {
        peg::Context<char, void, Diag> ordinary{input};
        peg::Context<char, void, Diag> capture{input};
        const auto expected = CaptureLoopFirst::parse_ast(ordinary);
        const auto actual = CaptureLoopFirst::parse_ast_capture(capture);
        CHECK(actual.has_value() == expected.has_value());
        CHECK(actual.has_value() == expected_value.has_value());
        if (expected_value) {
            REQUIRE(actual.has_value());
            CHECK(*actual == *expected_value);
        }
        CHECK(capture.mark() == ordinary.mark());
        CHECK(capture.cut_depth() == 0);
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    };
    for (const auto& [input, value] :
         {std::pair<std::string, std::optional<int>>{"1+2-3", 0},
          {"1", 1},
          {"1+", std::nullopt},
          {"1*2", std::nullopt}}) {
        check.operator()<peg::diag_full>(input, value);
        check.operator()<peg::diag_single>(input, value);
    }
}

struct PEG_GRAMMAR(CaptureScalarLoop, std::string)
{
    RULE(identifier) { return alpha >> *alnum; };
    ACT(identifier) = [](auto& ctx, peg::Span sp) -> std::string { return ctx.slice(sp); };
    RULE(digits) { return +digit; };
    ACT(digits) = [](auto& ctx, peg::Span sp) -> std::string { return ctx.slice(sp); };
    RULE(custom, std::size_t) { return +pred([](char c) { return c == 'x'; }); };
    ACT(custom) = [](peg::Span sp) -> std::size_t { return sp.end - sp.start; };
    RULE(backtrack) { return (*digit >> ch('!')) | *digit; };
    PEG_START(identifier);
};

static_assert(peg::detail::capture_scalar_leaf_v<peg::pred_t<peg::detail::alnum_fn>>);
static_assert(!peg::detail::capture_scalar_leaf_v<peg::tok_t<peg::ch<char>>>);
static_assert(!peg::detail::capture_scalar_leaf_v<peg::lit_t<2>>);

TEST_CASE("capture: scalar loops preserve values, backtracking and diagnostics")
{
    const auto check = []<class Diag>(auto rule, const std::string& input) {
        peg::Context<char, void, Diag> ordinary{input};
        peg::Context<char, void, Diag> capture{input};
        const auto expected = CaptureScalarLoop::parse_ast(rule, ordinary);
        const auto actual = CaptureScalarLoop::parse_ast_capture(rule, capture);
        CHECK(actual.has_value() == expected.has_value());
        if (expected) {
            REQUIRE(actual.has_value());
            CHECK(*actual == *expected);
        }
        CHECK(capture.mark() == ordinary.mark());
        CHECK(capture.cut_depth() == 0);
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    };
    const auto check_both = [&](auto rule, const std::string& input) {
        check.operator()<peg::diag_full>(rule, input);
        check.operator()<peg::diag_single>(rule, input);
    };
    check_both(CaptureScalarLoop::identifier, "abc123!");
    check_both(CaptureScalarLoop::digits, "123!");
    check_both(CaptureScalarLoop::digits, "!");
    check_both(CaptureScalarLoop::custom, "xxx!");
    check_both(CaptureScalarLoop::custom, "!");
    check_both(CaptureScalarLoop::backtrack, "123");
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

TEST_CASE("capture: FIRST dispatch keeps diagnostics after ordered-prefix fallback")
{
    const std::string input{"aa"};
    peg::Context<char, Events> ordinary{input, Events{}};
    peg::Context<char, Events> capture{input, Events{}};
    const auto expected = CaptureActions::parse_ast(ordinary);
    const auto actual = CaptureActions::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == *expected);
    CHECK(capture.user().actions == ordinary.user().actions);
    const auto reference = ordinary.take_error();
    const auto error = capture.take_error();
    REQUIRE(reference.has_value() == error.has_value());
    if (reference.has_value()) {
        CHECK(error->position() == reference->position());
        CHECK(std::ranges::equal(error->expected(), reference->expected()));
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

struct PEG_GRAMMAR(CaptureFactoredChoice, int)
{
    RULE(prefix) { return tok(rng('a', 'z')); };
    ACT(prefix) = [](auto&, peg::Span, char value) -> int { return value; };
    RULE(multi) { return prefix >> +(ch(',') >> prefix) >> ch('=') >> prefix; };
    ACT(multi) = [](auto&, peg::Span, int first, std::vector<int> more, int value) -> int {
        return 100000 + first * 1000 + static_cast<int>(more.size()) * 100 + value;
    };
    RULE(single) { return prefix >> ch('=') >> prefix; };
    ACT(single) = [](auto&, peg::Span, int first, int value) -> int {
        return 200000 + first * 1000 + value;
    };
    RULE(call) { return prefix; };
    ACT(call) = [](auto&, peg::Span, int value) -> int { return 300000 + value; };
    RULE(root) { return multi | single | call; };
    PEG_START(root);
};

TEST_CASE("capture: common-prefix plans preserve ordered suffix fallback")
{
    for (const std::string input :
         {std::string{"a"}, std::string{"a=b"}, std::string{"a,b=c"}, std::string{"a,b"},
          std::string{"="}}) {
        const auto check = [&input](auto diag) {
            using Diag = decltype(diag);
            peg::Context<char, void, Diag> ordinary{input};
            peg::Context<char, void, Diag> capture{input};
            const auto expected = CaptureFactoredChoice::parse_ast(ordinary);
            const auto actual = CaptureFactoredChoice::parse_ast_capture(capture);
            REQUIRE(expected.has_value() == actual.has_value());
            if (expected.has_value()) {
                CHECK(*actual == *expected);
            }
            CHECK(capture.mark() == ordinary.mark());
            const auto reference = ordinary.take_error();
            const auto error = capture.take_error();
            REQUIRE(reference.has_value() == error.has_value());
            if (reference.has_value()) {
                CHECK(error->position() == reference->position());
                CHECK(std::ranges::equal(error->expected(), reference->expected()));
            }
        };
        check(peg::diag_full{});
        check(peg::diag_single{});
    }
}

struct PEG_GRAMMAR(CaptureLeftRecursive, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> int { return digit - '0'; };
    RULE(more) { return root >> ch('+') >> number; };
    ACT(more) = [](auto&, peg::Span, int left, int right) -> int { return left + right; };
    RULE(root) { return more | number; };
    RULE(quiet, int) { return !root >> tok(alpha); };
    ACT(quiet) = [](auto&, peg::Span, char value) -> int { return value; };
    PEG_START(root);
};

TEST_CASE("capture: indirect left recursion grows and folds the final seed")
{
    for (const auto [input, expected] :
         {std::pair{"1", 1}, std::pair{"1+2", 3}, std::pair{"1+2+3", 6}, std::pair{"1+2+3+4", 10}}) {
        const std::string text{input};
        peg::Context ordinary{text};
        peg::Context capture{text};
        const auto reference = CaptureLeftRecursive::parse_ast(ordinary);
        const auto actual = CaptureLeftRecursive::parse_ast_capture(capture);
        REQUIRE(reference.has_value());
        REQUIRE(actual.has_value());
        CHECK(*actual == expected);
        CHECK(*actual == *reference);
        CHECK(capture.mark() == ordinary.mark());
        CHECK(capture.ended());
        CHECK(capture.node_count() == 0);
        CHECK(capture.memo_count() == 0);
        CHECK(capture.lr_top() == nullptr);
        CHECK(capture.cut_depth() == 0);
    }
}

TEST_CASE("capture: recognition-only mode keeps left-recursive growth")
{
    for (const std::string input :
         {std::string{"1"}, std::string{"1+2+3+4"}, std::string{"1+"}}) {
        peg::Context ordinary{input};
        peg::detail::CaptureRecognitionContext<peg::Context<char>> recognition{input};
        const bool expected = CaptureLeftRecursive::parse(ordinary);
        const auto [actual, records] =
            recognize_without_captures<CaptureLeftRecursive, CaptureLeftRecursive::root_tag>(
                recognition);
        CHECK(actual == expected);
        CHECK(records == 0);
        CHECK(recognition.mark() == ordinary.mark());
        CHECK(recognition.lr_top() == nullptr);
        const auto reference = ordinary.take_error();
        const auto error = recognition.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference.has_value()) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    }
}

template<class Diag>
void check_capture_loop_diagnostics(const std::string& input)
{
    peg::Context<char, void, Diag> ordinary{input};
    peg::Context<char, void, Diag> capture{input};
    const auto expected = CaptureLeftRecursive::parse_ast(ordinary);
    const auto actual = CaptureLeftRecursive::parse_ast_capture(capture);
    REQUIRE(expected.has_value() == actual.has_value());
    if (expected.has_value()) {
        CHECK(*actual == *expected);
    }
    CHECK(capture.mark() == ordinary.mark());
    const auto reference = ordinary.take_error();
    const auto error = capture.take_error();
    REQUIRE(reference.has_value() == error.has_value());
    if (reference.has_value()) {
        CHECK(error->position() == reference->position());
        CHECK(std::ranges::equal(error->expected(), reference->expected()));
    }
}

TEST_CASE("capture: loop LR preserves initial and final-round diagnostics")
{
    for (const std::string input :
         {std::string{}, std::string{"+"}, std::string{"1+"}, std::string{"1+2"}}) {
        check_capture_loop_diagnostics<peg::diag_full>(input);
        check_capture_loop_diagnostics<peg::diag_single>(input);
    }
}

TEST_CASE("capture: loop LR keeps failures behind a negative predicate quiet")
{
    const std::string input{"x"};
    const auto check = [&input](auto& ordinary, auto& capture) {
        const auto expected = CaptureLeftRecursive::parse_ast(CaptureLeftRecursive::quiet, ordinary);
        const auto actual =
            CaptureLeftRecursive::parse_ast_capture(CaptureLeftRecursive::quiet, capture);
        REQUIRE(expected.has_value());
        REQUIRE(actual.has_value());
        CHECK(*actual == *expected);
        CHECK(*actual == 'x');
        CHECK(capture.has_error() == ordinary.has_error());
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference.has_value()) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    };
    peg::Context<char, void, peg::diag_full> full_ordinary{input};
    peg::Context<char, void, peg::diag_full> full_capture{input};
    check(full_ordinary, full_capture);
    peg::Context<char, void, peg::diag_single> single_ordinary{input};
    peg::Context<char, void, peg::diag_single> single_capture{input};
    check(single_ordinary, single_capture);
}

struct PEG_GRAMMAR(CaptureRightRecursiveLR, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> int { return digit - '0'; };
    RULE(more) { return root >> ch('^') >> root; };
    ACT(more) = [](auto&, peg::Span, int left, int right) -> int { return left * 10 + right; };
    RULE(root) { return more | number; };
    PEG_START(root);
};

TEST_CASE("capture: a suffix that returns to the head keeps the generic LR path")
{
    const std::string input{"1^2^3"};
    peg::Context ordinary{input};
    peg::Context capture{input};
    const auto expected = CaptureRightRecursiveLR::parse_ast(ordinary);
    const auto actual = CaptureRightRecursiveLR::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == *expected);
    CHECK(capture.mark() == ordinary.mark());
    CHECK(capture.ended());
    CHECK(capture.node_count() == 0);
    CHECK(capture.memo_count() == 0);
}

struct PEG_GRAMMAR(CaptureSeedRollback, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> int { return digit - '0'; };
    RULE(bad) { return root >> ch('+') >> number >> ch('x'); };
    ACT(bad) = [](auto&, peg::Span, int left, int right) -> int {
        return left + right;
    };
    RULE(good) { return root >> ch('+') >> number; };
    ACT(good) = [](auto&, peg::Span, int left, int right) -> int {
        return left + right;
    };
    RULE(tail) { return bad | good; };
    RULE(root) { return tail | number; };
    RULE(top) { return root >> eof; };
    PEG_START(top);
};

TEST_CASE("capture: a shared seed survives nested alternation rollback and growth")
{
    const std::string input{"1+2+3"};
    peg::Context ordinary{input};
    peg::Context capture{input};
    const auto expected = CaptureSeedRollback::parse_ast(ordinary);
    const auto actual = CaptureSeedRollback::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == 6);
    CHECK(*actual == *expected);
    CHECK(capture.mark() == ordinary.mark());
    CHECK(capture.ended());
    CHECK(capture.node_count() == 0);
    CHECK(capture.memo_count() == 0);

    const std::string invalid{"1+2+"};
    peg::Context failed_ordinary{invalid};
    peg::Context failed_capture{invalid};
    CHECK_FALSE(CaptureSeedRollback::parse_ast(failed_ordinary).has_value());
    CHECK_FALSE(CaptureSeedRollback::parse_ast_capture(failed_capture).has_value());
    CHECK(failed_capture.mark() == failed_ordinary.mark());
    const auto reference = failed_ordinary.take_error();
    const auto error = failed_capture.take_error();
    REQUIRE(reference.has_value());
    REQUIRE(error.has_value());
    CHECK(error->position() == reference->position());
    CHECK(std::ranges::equal(error->expected(), reference->expected()));
}

struct PEG_GRAMMAR(CaptureDirectLR, peg::Span)
{
    RULE(root, peg::Span) { return (root >> ch('+')) | tok_lit("n"); };
    RULE(fixed, peg::Span) { return (fixed >> eps) | tok_lit("n"); };
    RULE(empty, peg::Span) {
        return matcher([](auto&, peg::Span sp) -> std::optional<peg::Span> { return sp; });
    };
    RULE(empty_root, peg::Span) { return (empty_root >> eps) | empty; };
    PEG_START(root);
};

TEST_CASE("capture: direct LR keeps the longest seed and stops at a fixed point")
{
    for (const std::string input : {std::string{"n"}, std::string{"n+"}, std::string{"n+++"}}) {
        peg::Context ordinary{input};
        peg::Context capture{input};
        const auto expected = CaptureDirectLR::parse_ast(ordinary);
        const auto actual = CaptureDirectLR::parse_ast_capture(capture);
        REQUIRE(expected.has_value());
        REQUIRE(actual.has_value());
        CHECK(actual->start == expected->start);
        CHECK(actual->end == expected->end);
        CHECK(actual->start == 0);
        CHECK(ordinary.ended());
        CHECK(capture.ended());
    }
    const auto check_fixed_point = [](auto rule, const std::string& input) {
        peg::Context ordinary{input};
        peg::Context capture{input};
        const auto expected = CaptureDirectLR::parse_ast(rule, ordinary);
        const auto actual = CaptureDirectLR::parse_ast_capture(rule, capture);
        REQUIRE(expected.has_value());
        REQUIRE(actual.has_value());
        CHECK(actual->start == expected->start);
        CHECK(actual->end == expected->end);
        CHECK(capture.mark() == ordinary.mark());
        CHECK(capture.mark() == input.size());
    };
    check_fixed_point(CaptureDirectLR::fixed, "n");
    check_fixed_point(CaptureDirectLR::empty_root, "");
}

struct PEG_GRAMMAR(CaptureMutualLR, int)
{
    RULE(x) { return tok('x'); };
    ACT(x) = [](auto&, peg::Span, char) -> int { return 0; };
    RULE(m) { return l >> 'm'; };
    ACT(m) = [](auto&, peg::Span, int left) -> int { return left + 1; };
    RULE(l) { return m | x; };
    PEG_START(l);
};

TEST_CASE("capture: mutual LR re-evaluates the cycle against the grown seed")
{
    for (const auto [input, expected] :
         {std::pair{"x", 0}, std::pair{"xm", 1}, std::pair{"xmm", 2}, std::pair{"xmmmm", 4}}) {
        const std::string text{input};
        peg::Context ordinary{text};
        peg::Context capture{text};
        const auto reference = CaptureMutualLR::parse_ast(ordinary);
        const auto actual = CaptureMutualLR::parse_ast_capture(capture);
        REQUIRE(reference.has_value());
        REQUIRE(actual.has_value());
        CHECK(*actual == expected);
        CHECK(*actual == *reference);
        CHECK(capture.ended());
        CHECK(capture.memo_count() == 0);
    }
}

struct PEG_GRAMMAR(CaptureFactoredLR, int)
{
    RULE(Name)
    {
        return pred([](char c) { return c >= 'a' && c <= 'z'; });
    };
    RULE(var_name) { return Name; };
    RULE(var_field) { return prefixexp >> '.' >> Name; };
    ACT(var_field) = [](auto&, peg::Span, int value, int) -> int {
        return value;
    };
    RULE(var) { return var_field | var_name; };
    RULE(prefixexp) { return var; };
    RULE(exp) { return prefixexp; };
    RULE(chunk) { return exp >> eof; };
    ACT(chunk) = [](auto&, peg::Span, int value) -> int {
        return value;
    };
    PEG_START(chunk);
};

TEST_CASE("capture: a factored indirect LR cycle does not publish a regressed seed")
{
    for (const std::string input : {std::string{"a"}, std::string{"a.b"}, std::string{"a.b.c"}}) {
        peg::Context ordinary{input};
        peg::Context capture{input};
        const auto expected = CaptureFactoredLR::parse_ast(ordinary);
        const auto actual = CaptureFactoredLR::parse_ast_capture(capture);
        REQUIRE(expected.has_value());
        REQUIRE(actual.has_value());
        CHECK(*actual == *expected);
        CHECK(capture.ended());
    }
}

struct PEG_GRAMMAR(CaptureCutLR, int)
{
    RULE(n) { return tok(digit); };
    ACT(n) = [](auto&, peg::Span, char digit) -> int {
        return digit - '0';
    };
    RULE(tail) { return e >> '+' >> commit(cut >> n); };
    ACT(tail) = [](auto&, peg::Span, int left, int right) -> int {
        return left + right;
    };
    RULE(e) { return tail | n; };
    RULE(root) { return e >> eof; };
    ACT(root) = [](auto&, peg::Span, int value) -> int {
        return value;
    };
    PEG_START(root);
};

TEST_CASE("capture: LR growth survives cut and Abort supersedes the provisional seed")
{
    const std::string valid{"1+2+3+4"};
    peg::Context ordinary{valid};
    peg::Context capture{valid};
    const auto expected = CaptureCutLR::parse_ast(ordinary);
    const auto actual = CaptureCutLR::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == 10);
    CHECK(*actual == *expected);
    CHECK(capture.ended());
    CHECK(capture.lr_top() == nullptr);
    CHECK(capture.cut_depth() == 0);

    const std::string invalid{"1+2+"};
    peg::Context<char, void, peg::diag_full> full_ordinary{invalid};
    peg::Context<char, void, peg::diag_full> full_capture{invalid};
    CHECK_FALSE(CaptureCutLR::parse_ast(full_ordinary).has_value());
    CHECK_FALSE(CaptureCutLR::parse_ast_capture(full_capture).has_value());
    CHECK(full_capture.mark() == full_ordinary.mark());
    const auto reference = full_ordinary.take_error();
    const auto error = full_capture.take_error();
    REQUIRE(reference.has_value());
    REQUIRE(error.has_value());
    CHECK(error->position() == reference->position());
    CHECK(std::ranges::equal(error->expected(), reference->expected()));

    peg::Context<char, void, peg::diag_single> single_ordinary{invalid};
    peg::Context<char, void, peg::diag_single> single_capture{invalid};
    CHECK_FALSE(CaptureCutLR::parse_ast(single_ordinary).has_value());
    CHECK_FALSE(CaptureCutLR::parse_ast_capture(single_capture).has_value());
    const auto single_reference = single_ordinary.take_error();
    const auto single_error = single_capture.take_error();
    REQUIRE(single_reference.has_value());
    REQUIRE(single_error.has_value());
    CHECK(single_error->position() == single_reference->position());
    CHECK(std::ranges::equal(single_error->expected(), single_reference->expected()));
    CHECK(single_capture.lr_top() == nullptr);
    CHECK(single_capture.cut_depth() == 0);
}

struct PEG_GRAMMAR(CaptureLexemeLR, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto&, peg::Span, char digit) -> int { return digit - '0'; };
    RULE(more) { return lexeme(root >> ch('+') >> number); };
    ACT(more) = [](auto&, peg::Span, int left, int right) -> int { return left + right; };
    RULE(root) { return more | number; };
    PEG_START(root);
};

TEST_CASE("capture: LR identity keeps the tree executor's skip-mode boundary")
{
    const std::string input{"1+2"};
    peg::Context ordinary{input};
    peg::Context capture{input};
    const auto expected = CaptureLexemeLR::parse_ast(ordinary);
    const auto actual = CaptureLexemeLR::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == *expected);
    CHECK(capture.mark() == ordinary.mark());
}

struct PEG_GRAMMAR(CaptureLRActions, int)
{
    RULE(number) { return tok(digit); };
    ACT(number) = [](auto& ctx, peg::Span, char digit) -> int {
        ctx.user().actions.push_back('n');
        return digit - '0';
    };
    RULE(more) { return root >> ch('+') >> number; };
    ACT(more) = [](auto& ctx, peg::Span, int left, int right) -> int {
        ctx.user().actions.push_back('m');
        return left + right;
    };
    RULE(root) { return more | number; };
    ACT(root) = [](auto& ctx, peg::Span, int value) -> int {
        ctx.user().actions.push_back('r');
        return value;
    };
    RULE(top) { return root >> eof; };
    ACT(top) = [](auto& ctx, peg::Span, int value) -> int {
        ctx.user().actions.push_back('t');
        return value;
    };
    PEG_START(top);
};

TEST_CASE("capture: LR folds only the final captures in tree action order")
{
    const std::string valid{"1+2+3"};
    peg::Context<char, Events> ordinary{valid, Events{}};
    peg::Context<char, Events> capture{valid, Events{}};
    const auto expected = CaptureLRActions::parse_ast(ordinary);
    const auto actual = CaptureLRActions::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == *expected);
    CHECK(capture.user().actions == ordinary.user().actions);

    const std::string invalid{"1+"};
    peg::Context<char, Events> failed{invalid, Events{}};
    CHECK_FALSE(CaptureLRActions::parse_ast_capture(failed).has_value());
    CHECK(failed.user().actions.empty());
    CHECK(failed.lr_top() == nullptr);
    CHECK(failed.cut_depth() == 0);
}

TEST_CASE("capture: a long LR chain preserves every seed subtree")
{
    std::string input{"1"};
    for (int i = 1; i < 200; ++i) {
        input += "+1";
    }
    peg::Context ordinary{input};
    peg::Context capture{input};
    const auto expected = CaptureLeftRecursive::parse_ast(ordinary);
    const auto actual = CaptureLeftRecursive::parse_ast_capture(capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(*actual == 200);
    CHECK(*actual == *expected);
    CHECK(capture.ended());
    CHECK(capture.memo_count() == 0);
}

struct PEG_GRAMMAR(CaptureThrowLR, int)
{
    RULE(n) { return tok('n'); };
    ACT(n) = [](auto&, peg::Span, char) -> int {
        return 0;
    };
    RULE(bomb)
    {
        return matcher([](auto& ctx, peg::Span) -> std::optional<peg::Span> {
            ++ctx.user().throws;
            static volatile const bool always = true;
            if (always) {
                throw std::runtime_error{"capture LR matcher"};
            }
            return std::nullopt;
        });
    };
    ACT(bomb) = [](auto&, peg::Span, peg::Span) -> int {
        return 0;
    };
    RULE(tail) { return root >> bomb; };
    ACT(tail) = [](auto&, peg::Span, int, int) -> int {
        return 0;
    };
    RULE(root) { return tail | n; };
    PEG_START(root);
};

TEST_CASE("capture: an exception during LR growth unwinds every frame")
{
    const std::string input{"n"};
    peg::Context<char, Events> ctx{input, Events{}};
    CHECK_THROWS_AS(static_cast<void>(CaptureThrowLR::parse_ast_capture(ctx)),
                    const std::runtime_error&);
    CHECK(ctx.user().throws == 1);
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);
    CHECK(ctx.memo_count() == 0);
    ctx.reset(0);
    CHECK_THROWS_AS(static_cast<void>(CaptureThrowLR::parse_ast_capture(ctx)),
                    const std::runtime_error&);
    CHECK(ctx.user().throws == 2);
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);
}

} // namespace
