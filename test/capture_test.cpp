#include "doctest.h"

#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "support.hpp"
#include "peglib/capture.h"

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

// A nullable rule on the left edge of a branch. When the element is not the
// branch's first, the rule succeeds with nothing consumed: it records the
// failures inside it and no failure of its own, exactly as the tree executor
// does when it runs it.
struct PEG_GRAMMAR(CaptureNullableRule, void)
{
    RULE(name) { return alpha >> *alpha; };
    RULE(words) { return *name; };
    RULE(lines) { return +words; };
    RULE(choice) { return (name >> ch(',')) | words; };
    RULE(head) { return words >> ch(';'); };
    RULE(many) { return lines >> ch(';'); };
    RULE(either) { return choice >> ch(';'); };
    RULE(root) { return head | ch('/'); };
    RULE(roots) { return many | ch('/'); };
    RULE(eithers) { return either | ch('/'); };
    PEG_START(root);
};

// One rule through the tree executor and through the capture executor with its
// records: result, consumption and diagnostics.
template<class G, class Tag, class Diag>
void check_capture_like_tree(peg::rule_ref<Tag> rule, const std::string& input)
{
    peg::Context<char, void, Diag> ordinary{input};
    peg::Context<char, void, Diag> capture_input{input};
    peg::detail::CaptureContext capture{capture_input};
    const bool expected = G::parse(rule, ordinary);
    const auto actual = peg::detail::run_capture<G, Tag>(capture);
    CHECK(actual.success == expected);
    CHECK(capture_input.mark() == ordinary.mark());
    const auto reference = ordinary.take_error();
    const auto error = capture_input.take_error();
    REQUIRE(reference.has_value() == error.has_value());
    if (reference) {
        CHECK(error->position() == reference->position());
        CHECK(std::ranges::equal(error->expected(), reference->expected()));
    }
}

template<class G, class Tag>
void check_capture_like_tree_both(peg::rule_ref<Tag> rule, const std::string& input)
{
    check_capture_like_tree<G, Tag, peg::diag_full>(rule, input);
    check_capture_like_tree<G, Tag, peg::diag_single>(rule, input);
}

using VoidRuleContext = peg::Context<char, void, peg::diag_full>;
using NullableWords =
    peg::detail::bound_rule<CaptureNullableRule, CaptureNullableRule::words_tag, true>;
using NullableHead =
    peg::detail::bound_rule<CaptureNullableRule, CaptureNullableRule::head_tag, true>;
static_assert(peg::detail::StaticInfo<NullableWords>::first_known);
static_assert(peg::detail::StaticInfo<NullableWords>::nullable ==
              peg::detail::CaptureNullability::yes);
static_assert(!peg::detail::StaticInfo<NullableWords>::dispatchable);
static_assert(peg::detail::StaticInfo<NullableHead>::nullable ==
              peg::detail::CaptureNullability::no);
static_assert(peg::detail::StaticInfo<NullableHead>::dispatchable);
static_assert(peg::detail::StaticInfo<NullableHead>::effects == peg::detail::CaptureEffect::none);
// A void body and no action: the rule boundary is kept for diagnostics alone.
static_assert(peg::detail::OutputPlan<NullableWords, VoidRuleContext>::kind ==
              peg::detail::CaptureOutput::rule);
static_assert(peg::detail::OutputPlan<NullableWords, VoidRuleContext>::minimal);
static_assert(!peg::detail::OutputPlan<NullableWords, VoidRuleContext>::produces_node);

TEST_CASE("capture: a nullable rule on a skipped left edge records no failure of its own")
{
    for (const std::string input : {std::string{"#"}, std::string{"/"}, std::string{"a;"},
                                    std::string{"ab;"}}) {
        check_capture_like_tree_both<CaptureNullableRule>(CaptureNullableRule::root, input);
        check_capture_like_tree_both<CaptureNullableRule>(CaptureNullableRule::roots, input);
    }
    for (const std::string input : {std::string{"#"}, std::string{"/"}, std::string{";"},
                                    std::string{"a,;"}, std::string{"ab,;"}, std::string{"a"}}) {
        check_capture_like_tree_both<CaptureNullableRule>(CaptureNullableRule::eithers, input);
    }
    {
        // The nullable rules were not recorded as having failed.
        const std::string input{"#"};
        peg::Context<char, void, peg::diag_full> capture_input{input};
        peg::detail::CaptureContext capture{capture_input};
        CHECK_FALSE(peg::detail::run_capture<CaptureNullableRule, CaptureNullableRule::roots_tag>(
                        capture)
                        .success);
        const auto error = capture_input.take_error();
        REQUIRE(error.has_value());
        CHECK_FALSE(error->expected().empty());
        for (const auto& item : error->expected()) {
            CHECK(std::string_view{item.text} != "words");
            CHECK(std::string_view{item.text} != "lines");
        }
    }
}

// A predicate or matcher with a class: a branch that starts with it is
// skipped, and the function is not called, on any element outside the class.
// The class accepts exactly what the function accepts.
struct is_x_fn
{
    static constexpr bool classified = true;
    static constexpr bool contains(char c) noexcept { return c == 'x'; }

    inline static int calls = 0;

    bool operator()(char c) const
    {
        ++calls;
        return contains(c);
    }
};

// No class: the ordered path calls the function to find out.
struct count_x_fn
{
    inline static int calls = 0;

    bool operator()(char c) const
    {
        ++calls;
        return c == 'x';
    }
};

// [ ... ]: consumes at least two elements, so it never matches empty.
struct bracket_fn
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    static constexpr bool contains(char c) noexcept { return c == '['; }

    inline static int calls = 0;

    template<class Ctx>
    std::optional<peg::Span> operator()(Ctx& c, peg::Span) const
    {
        ++calls;
        const std::size_t start = c.mark();
        if (start >= c.input_size() || c.at(start) != '[') {
            return std::nullopt;
        }
        std::size_t i = start;
        while (i < c.input_size() && c.at(i) != ']') {
            ++i;
        }
        if (i >= c.input_size()) {
            return std::nullopt;
        }
        return peg::Span{start, i + 1};
    }
};

// Matches empty on any element: nullable, whatever the element is.
struct always_fn
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = true;
    static constexpr bool contains(char) noexcept { return true; }

    inline static int calls = 0;

    template<class Ctx>
    std::optional<peg::Span> operator()(Ctx& c, peg::Span) const
    {
        ++calls;
        return peg::Span{c.mark(), c.mark()};
    }
};

struct PEG_GRAMMAR(CaptureClassified, void)
{
    static constexpr auto x_only() { return pred(is_x_fn{}); }
    static constexpr auto counted_x() { return pred(count_x_fn{}); }
    static constexpr auto bracket = matcher(bracket_fn{});
    static constexpr auto always = matcher(always_fn{});
    static constexpr auto unknown =
        matcher([](auto&, peg::Span) -> std::optional<peg::Span> { return std::nullopt; });
    RULE(xroot) { return (x_only() >> ch('1')) | ch('/'); };
    RULE(lroot) { return (counted_x() >> ch('1')) | ch('/'); };
    RULE(bracketed) { return bracket >> ch('!'); };
    ACT(bracketed) = [](auto&, peg::Span, peg::Span) {};
    RULE(mroot) { return bracketed | ch('/'); };
    RULE(emptied) { return always >> ch(';'); };
    ACT(emptied) = [](auto&, peg::Span, peg::Span) {};
    RULE(eroot) { return emptied | ch('/'); };
    RULE(unmatched) { return unknown >> ch('!'); };
    ACT(unmatched) = [](auto&, peg::Span, peg::Span) {};
    RULE(uroot) { return unmatched | ch('/'); };
    PEG_START(xroot);
};

// One rule of CaptureClassified through the capture executor.
template<class Tag>
bool capture_recognizes(auto& input)
{
    peg::detail::CaptureContext capture{input};
    return peg::detail::run_capture<CaptureClassified, Tag>(capture).success;
}

static_assert(peg::predicate_class<is_x_fn, char>::known);
static_assert(peg::predicate_class<is_x_fn, char>::contains('x'));
static_assert(!peg::predicate_class<is_x_fn, char>::contains('y'));
static_assert(!peg::predicate_class<count_x_fn, char>::known);
static_assert(peg::matcher_class<bracket_fn, char>::known);
static_assert(!peg::matcher_class<bracket_fn, char>::zero_width);
static_assert(peg::matcher_class<always_fn, char>::zero_width);
static_assert(peg::detail::StaticInfo<peg::pred_t<is_x_fn>>::dispatchable);
static_assert(peg::detail::StaticInfo<peg::pred_t<count_x_fn>>::nullable ==
              peg::detail::CaptureNullability::unknown);
static_assert(!peg::detail::StaticInfo<peg::pred_t<count_x_fn>>::dispatchable);
static_assert(peg::detail::StaticInfo<peg::matcher_t<bracket_fn>>::dispatchable);
// A matcher that may match empty is nullable on every element.
static_assert(peg::detail::StaticInfo<peg::matcher_t<always_fn>>::may_be_nullable);
static_assert(!peg::detail::StaticInfo<peg::matcher_t<always_fn>>::dispatchable);
static_assert(peg::detail::capture_cut_free_v<CaptureClassified, CaptureClassified::mroot_tag>);
static_assert(!peg::detail::capture_cut_free_v<CaptureClassified, CaptureClassified::uroot_tag>);

TEST_CASE("capture: a classified predicate or matcher is not called outside its class")
{
    {
        is_x_fn::calls = 0;
        const std::string input{"/"};
        peg::Context<char> capture_input{input};
        CHECK(capture_recognizes<CaptureClassified::xroot_tag>(capture_input));
        CHECK(capture_input.mark() == 1);
        CHECK(is_x_fn::calls == 0);
    }
    {
        // Without a class the predicate is called to find out.
        count_x_fn::calls = 0;
        const std::string input{"/"};
        peg::Context<char> capture_input{input};
        CHECK(capture_recognizes<CaptureClassified::lroot_tag>(capture_input));
        CHECK(count_x_fn::calls == 1);
    }
    {
        bracket_fn::calls = 0;
        const std::string input{"/"};
        peg::Context<char> capture_input{input};
        CHECK(capture_recognizes<CaptureClassified::mroot_tag>(capture_input));
        CHECK(bracket_fn::calls == 0);
    }
    {
        bracket_fn::calls = 0;
        const std::string input{"[ab]!"};
        peg::Context<char> capture_input{input};
        CHECK(capture_recognizes<CaptureClassified::mroot_tag>(capture_input));
        CHECK(capture_input.mark() == input.size());
        CHECK(bracket_fn::calls == 1);
    }
    {
        // A matcher that may match empty is run whatever the element is.
        always_fn::calls = 0;
        const std::string input{"/"};
        peg::Context<char> capture_input{input};
        CHECK(capture_recognizes<CaptureClassified::eroot_tag>(capture_input));
        CHECK(always_fn::calls == 1);
    }
    for (const std::string input : {std::string{"/"}, std::string{"x1"}, std::string{"y1"},
                                    std::string{"x/"}}) {
        check_capture_like_tree_both<CaptureClassified>(CaptureClassified::xroot, input);
        check_capture_like_tree_both<CaptureClassified>(CaptureClassified::lroot, input);
    }
    for (const std::string input : {std::string{"/"}, std::string{"[a]!"}, std::string{"[a"},
                                    std::string{"]"}, std::string{"!"}}) {
        check_capture_like_tree_both<CaptureClassified>(CaptureClassified::mroot, input);
        check_capture_like_tree_both<CaptureClassified>(CaptureClassified::uroot, input);
    }
    for (const std::string input : {std::string{"/"}, std::string{";"}, std::string{"x;"}}) {
        check_capture_like_tree_both<CaptureClassified>(CaptureClassified::eroot, input);
    }
}

// What may happen on the way to a branch's deciding element: a cut, a commit
// or attempt region, a matcher without a class, a rule that may left-recurse.
// None of it is skipped or put in a table; the branch runs.
struct PEG_GRAMMAR(CaptureEffects, void)
{
    static constexpr auto unknown_matcher =
        matcher([](auto&, peg::Span) -> std::optional<peg::Span> { return std::nullopt; });
    RULE(guard) { return commit(cut >> ch('b')); };
    RULE(head) { return guard >> ch('c'); };
    RULE(root) { return head | ch('/'); };
    // The cut is after the deciding element: not on the left edge.
    RULE(after) { return ch('a') >> commit(cut >> alpha); };
    RULE(later) { return after | ch('/'); };
    RULE(unmatched) { return unknown_matcher >> ch('!'); };
    ACT(unmatched) = [](auto&, peg::Span, peg::Span) {};
    RULE(unknown) { return unmatched | ch('/'); };
    RULE(tries) { return attempt(commit(cut >> ch('b'))); };
    RULE(tried) { return tries >> ch('c'); };
    RULE(attempted) { return tried | ch('/') | ch('x') | ch('y'); };
    RULE(lr) { return (lr >> ch('+') >> ch('n')) | ch('n'); };
    RULE(lroot) { return (lr >> ch('!')) | ch('/') | ch('x') | ch('y'); };
    PEG_START(root);
};

template<class Tag>
using EffectOf = peg::detail::StaticInfo<peg::detail::bound_rule<CaptureEffects, Tag, true>>;
static_assert(EffectOf<CaptureEffects::guard_tag>::effects == peg::detail::CaptureEffect::cut);
static_assert(EffectOf<CaptureEffects::head_tag>::effects == peg::detail::CaptureEffect::cut);
static_assert(!EffectOf<CaptureEffects::head_tag>::dispatchable);
static_assert(EffectOf<CaptureEffects::after_tag>::effects == peg::detail::CaptureEffect::none);
static_assert(EffectOf<CaptureEffects::after_tag>::dispatchable);
static_assert(EffectOf<CaptureEffects::unmatched_tag>::effects ==
              peg::detail::CaptureEffect::matcher);
static_assert(EffectOf<CaptureEffects::tries_tag>::effects == peg::detail::CaptureEffect::cut);
static_assert(EffectOf<CaptureEffects::tried_tag>::effects == peg::detail::CaptureEffect::cut);
static_assert(EffectOf<CaptureEffects::lr_tag>::effects ==
              peg::detail::CaptureEffect::left_recursion);
static_assert(!EffectOf<CaptureEffects::lr_tag>::dispatchable);
using EffectsContext = peg::Context<char, void, peg::diag_full>;
template<class Tag>
using EffectRule = peg::detail::bound_rule<CaptureEffects, Tag, true>;
static_assert(peg::detail::OutputPlan<EffectRule<CaptureEffects::lr_tag>, EffectsContext>::kind ==
              peg::detail::CaptureOutput::shared_graph);
// head has no action and a void body: a boundary kept for diagnostics alone.
static_assert(peg::detail::OutputPlan<EffectRule<CaptureEffects::head_tag>, EffectsContext>::
                  kind == peg::detail::CaptureOutput::rule);
static_assert(
    peg::detail::OutputPlan<EffectRule<CaptureEffects::head_tag>, EffectsContext>::minimal);
static_assert(peg::detail::OutputPlan<EffectRule<CaptureEffects::unmatched_tag>,
                                       EffectsContext>::kind == peg::detail::CaptureOutput::rule);
static_assert(
    !peg::detail::OutputPlan<EffectRule<CaptureEffects::unmatched_tag>, EffectsContext>::minimal);
// attempted has a table, and every element of it says: the ordered path from
// the first branch, which begins with an attempt.
using AttemptedBody = peg::detail::bind_t<
    CaptureEffects,
    decltype(CaptureEffects::attempted_tag::body<CaptureEffects>()),
    true>;
static_assert(peg::detail::capture_choice_supported<AttemptedBody, EffectsContext>());
constexpr peg::detail::CaptureChoicePlan<AttemptedBody, EffectsContext> attempted_plan{
    peg::detail::capture_body_value<CaptureEffects, CaptureEffects::attempted_tag, true>(),
    "attempted"};
static_assert(attempted_plan.entry('x').first == 0);
static_assert(attempted_plan.entry('x').result == peg::detail::CaptureChoiceResult::generic);

TEST_CASE("capture: cut, commit, unknown matchers and left recursion on a left edge are run, "
          "not skipped")
{
    for (const std::string input : {std::string{"/"}, std::string{"bc"}, std::string{"c"},
                                    std::string{"b"}, std::string{"bx"}}) {
        check_capture_like_tree_both<CaptureEffects>(CaptureEffects::root, input);
    }
    for (const std::string input : {std::string{"/"}, std::string{"ab"}, std::string{"a"},
                                    std::string{"ac"}}) {
        check_capture_like_tree_both<CaptureEffects>(CaptureEffects::later, input);
    }
    for (const std::string input : {std::string{"/"}, std::string{"!"}, std::string{"x!"}}) {
        check_capture_like_tree_both<CaptureEffects>(CaptureEffects::unknown, input);
    }
    for (const std::string input : {std::string{"/"}, std::string{"bc"}, std::string{"x"},
                                    std::string{"b"}, std::string{"bx"}}) {
        check_capture_like_tree_both<CaptureEffects>(CaptureEffects::attempted, input);
    }
    for (const std::string input : {std::string{"n!"}, std::string{"n+n!"}, std::string{"/"},
                                    std::string{"x"}, std::string{"n"}, std::string{"n+"}}) {
        check_capture_like_tree_both<CaptureEffects>(CaptureEffects::lroot, input);
    }
}

TEST_CASE("capture: a cut that is armed on the way to the deciding element aborts")
{
    // On '/' the first branch of root is not skipped: guard runs, its cut is
    // armed, and the failure after it is an Abort that reaches the caller.
    const std::string input{"/"};
    peg::Context<char, void, peg::diag_full> capture_input{input};
    peg::detail::CaptureContext capture{capture_input};
    const auto result =
        peg::detail::run_capture<CaptureEffects, CaptureEffects::root_tag>(capture);
    CHECK(result.success == false);
    CHECK(result.aborted == true);
}

// The choice tables are constant expressions.
using CaptureCharContext = peg::Context<char>;
constexpr peg::detail::CaptureChoicePlan<CaptureDenseRootBody, CaptureCharContext>
    dense_root_plan{
        peg::detail::capture_body_value<CaptureDenseChoice, CaptureDenseChoice::root_tag, true>(),
        "root"};
static_assert(
    peg::detail::capture_constexpr_body_v<CaptureDenseChoice, CaptureDenseChoice::root_tag, true>);
static_assert(peg::detail::capture_constexpr_plan_v<CaptureDenseChoice,
                                                    CaptureDenseChoice::root_tag,
                                                    true,
                                                    CaptureCharContext,
                                                    CaptureDenseRootBody>);
// 'a' begins both "ab!" and "a?": a group, in the grammar's order.
static_assert(dense_root_plan.entry('a').first == 0);
static_assert(dense_root_plan.entry('a').result == peg::detail::CaptureChoiceResult::group);
static_assert(dense_root_plan.entry('b').first == 2);
static_assert(dense_root_plan.entry('b').result == peg::detail::CaptureChoiceResult::direct);
static_assert(dense_root_plan.entry('d').result == peg::detail::CaptureChoiceResult::direct);
static_assert(dense_root_plan.entry('x').result == peg::detail::CaptureChoiceResult::no_match);
static_assert(dense_root_plan.element_kind == peg::detail::CaptureKeyKind::character);
static_assert(dense_root_plan.size == 256);

using CaptureTokenContext = peg::Context<CaptureChoiceToken>;
constexpr peg::detail::CaptureChoicePlan<CaptureTokenRootBody, CaptureTokenContext>
    token_root_plan{
        peg::detail::capture_body_value<CaptureTokenChoice, CaptureTokenChoice::root_tag, true>(),
        "root"};
// 256 begins both "256 1 10" and "256 11"; 1 is nobody's first token.
static_assert(token_root_plan.entry(256).first == 0);
static_assert(token_root_plan.entry(256).result == peg::detail::CaptureChoiceResult::group);
static_assert(token_root_plan.entry(300).first == 2);
static_assert(token_root_plan.entry(300).result == peg::detail::CaptureChoiceResult::direct);
static_assert(token_root_plan.entry(1).result == peg::detail::CaptureChoiceResult::no_match);
static_assert(token_root_plan.entry(999).result == peg::detail::CaptureChoiceResult::no_match);
static_assert(token_root_plan.element_kind == peg::detail::CaptureKeyKind::token_id);

// What the output is made of. CaptureShapes yields values: a choice of them
// is a choice, a repeated value a repetition, a value leaf a leaf, and a rule
// without an action over a value forwards the value.
using ShapesNumber = peg::detail::bound_rule<CaptureShapes, CaptureShapes::number_tag, true>;
using ShapesBranch = peg::detail::bound_rule<CaptureShapes, CaptureShapes::branch_tag, true>;
using ShapesSpanBody =
    peg::detail::bind_t<CaptureShapes, decltype(CaptureShapes::span_tag::body<CaptureShapes>()),
                        true>;
static_assert(peg::detail::OutputPlan<CaptureDenseRootBody, CaptureCharContext>::kind ==
              peg::detail::CaptureOutput::choice);
static_assert(peg::detail::OutputPlan<ShapesSpanBody, CaptureCharContext>::kind ==
              peg::detail::CaptureOutput::leaf);
static_assert(peg::detail::OutputPlan<ShapesBranch, CaptureCharContext>::kind ==
              peg::detail::CaptureOutput::none);
static_assert(peg::detail::OutputPlan<ShapesNumber, CaptureCharContext>::kind ==
              peg::detail::CaptureOutput::rule);
static_assert(peg::detail::OutputPlan<peg::star<true, ShapesNumber>, CaptureCharContext>::kind ==
              peg::detail::CaptureOutput::repetition);
static_assert(peg::detail::OutputPlan<ShapesNumber, CaptureCharContext>::produces_node);
static_assert(
    peg::detail::OutputPlan<peg::seq<true, ShapesNumber, ShapesNumber>, CaptureCharContext>::kind ==
    peg::detail::CaptureOutput::none);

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
static_assert(peg::detail::capture_cut_free_v<CaptureScalarLoop, CaptureScalarLoop::backtrack_tag>);
static_assert(!peg::detail::capture_cut_free_v<CaptureLoopFirst, CaptureLoopFirst::committed_tag>);

template<class Diag>
struct CutOperationContext : peg::Context<char, void, Diag>
{
    using Base = peg::Context<char, void, Diag>;
    using Base::Base;
    using capture_base = Base;

    std::size_t scopes = 0;
    std::size_t floor_updates = 0;
    std::size_t diagnostic_pushes = 0;
    std::size_t lr_pushes = 0;

    void diagnostic_push(typename Base::DiagnosticFrame* frame) noexcept
    {
        ++diagnostic_pushes;
        Base::diagnostic_push(frame);
    }
    void lr_push(typename Base::LRFrame* frame) noexcept
    {
        ++lr_pushes;
        Base::lr_push(frame);
    }

    void init_cut(typename Base::Scope scope = Base::Scope::alt)
    {
        ++scopes;
        Base::init_cut(scope);
    }
    void iteration_matched(std::size_t end) noexcept
    {
        ++floor_updates;
        Base::iteration_matched(end);
    }
};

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

TEST_CASE("capture: a cut-free entry runs no cut, floor or LR operations")
{
    static_assert(sizeof(peg::Context<char>::DiagnosticFrame) < sizeof(peg::Context<char>::LRFrame));
    const auto check_free = []<class Diag> {
        const std::string input{"123"};
        CutOperationContext<Diag> ctx{input};
        const auto result = CaptureScalarLoop::parse_ast_capture(CaptureScalarLoop::backtrack, ctx);
        REQUIRE(result.has_value());
        CHECK(ctx.scopes == 0);
        CHECK(ctx.floor_updates == 0);
        CHECK(ctx.lr_pushes == 0);
        CHECK(ctx.diagnostic_pushes != 0);
        CHECK(ctx.cut_depth() == 0);
    };
    check_free.operator()<peg::diag_full>();
    check_free.operator()<peg::diag_single>();

    const std::string input{"123"};
    CutOperationContext<peg::diag_none> none{input};
    REQUIRE(CaptureScalarLoop::parse_ast_capture(CaptureScalarLoop::backtrack, none).has_value());
    CHECK(none.scopes == 0);
    CHECK(none.floor_updates == 0);
    CHECK(none.lr_pushes == 0);
    CHECK(none.diagnostic_pushes == 0);

    const auto check_tracked = []<class Diag> {
        const std::string input{"+123"};
        CutOperationContext<Diag> ctx{input};
        const auto result = CaptureLoopFirst::parse_ast_capture(CaptureLoopFirst::committed, ctx);
        REQUIRE(result.has_value());
        CHECK(ctx.scopes != 0);
        CHECK(ctx.lr_pushes != 0);
        CHECK(ctx.cut_depth() == 0);
    };
    check_tracked.operator()<peg::diag_full>();
    check_tracked.operator()<peg::diag_single>();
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
    RULE(direct) { return number >> +(ch(',') >> number); };
    ACT(direct) = [](auto&, peg::Span, std::vector<MoveNode> values) -> MoveNode {
        REQUIRE(values.capacity() == values.size());
        int total = 0;
        for (const auto& item : values) {
            total += item.value;
        }
        return {total, std::make_unique<MoveNode>(std::move(values.front()))};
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

template<class Diag>
void check_direct_move_list()
{
    const std::string input{"1,2,3"};
    peg::Context<char, void, Diag> ordinary{input};
    peg::Context<char, void, Diag> capture{input};
    auto expected = CaptureMoves::parse_ast(CaptureMoves::direct, ordinary);
    auto actual = CaptureMoves::parse_ast_capture(CaptureMoves::direct, capture);
    REQUIRE(expected.has_value());
    REQUIRE(actual.has_value());
    CHECK(actual->value == 6);
    CHECK(expected->value == actual->value);
    REQUIRE(actual->child != nullptr);
    CHECK(actual->child->value == 1);
    CHECK(ordinary.mark() == input.size());
    CHECK(capture.mark() == ordinary.mark());
}

TEST_CASE("capture: a direct separated-list action composes move-only values")
{
    check_direct_move_list<peg::diag_full>();
    check_direct_move_list<peg::diag_single>();
    check_direct_move_list<peg::diag_none>();
}

struct ContinuationState
{
    std::string trace;
    int alive = 0;
    int created = 0;
    int destroyed = 0;
    int moves = 0;
    bool throw_second = false;
    bool throw_third = false;
    bool throw_parent = false;
};

struct ContinuationValue
{
    ContinuationState* state = nullptr;
    int id = 0;
    bool moved = false;

    ContinuationValue() = default;
    ContinuationValue(ContinuationState* s, int value) : state{s}, id{value}
    {
        ++state->alive;
        ++state->created;
    }
    ContinuationValue(ContinuationValue&& other) noexcept : state{other.state}, id{other.id}
    {
        other.moved = true;
        if (state) {
            ++state->moves;
            ++state->alive;
            ++state->created;
        }
    }
    ContinuationValue(const ContinuationValue&) = delete;
    ContinuationValue& operator=(const ContinuationValue&) = delete;
    ContinuationValue& operator=(ContinuationValue&&) = delete;
    ~ContinuationValue()
    {
        if (state) {
            --state->alive;
            ++state->destroyed;
        }
    }
};

struct PEG_GRAMMAR(ContinuationProbe, int)
{
    RULE(first, ContinuationValue) { return tok('a'); };
    ACT(first) = [](auto& c, peg::Span, char) -> ContinuationValue {
        c.user().trace += "fold1;";
        return ContinuationValue{&c.user(), 1};
    };
    RULE(second, ContinuationValue) { return tok('b'); };
    ACT(second) = [](auto& c, peg::Span, char) -> ContinuationValue {
        c.user().trace += "fold2;";
        CHECK(c.user().alive >= 1);
        if (c.user().throw_second) {
            throw std::runtime_error{"second"};
        }
        return ContinuationValue{&c.user(), 2};
    };
    RULE(third, ContinuationValue) { return tok('c'); };
    ACT(third) = [](auto& c, peg::Span, char) -> ContinuationValue {
        c.user().trace += "fold3;";
        CHECK(c.user().alive >= 2);
        if (c.user().throw_third) {
            throw std::runtime_error{"third"};
        }
        return ContinuationValue{&c.user(), 3};
    };
    RULE(root) { return first >> second >> third; };
    ACT(root) = [](auto& c, peg::Span, ContinuationValue a, ContinuationValue b,
                   ContinuationValue d) -> int {
        CHECK_FALSE(a.moved);
        CHECK_FALSE(b.moved);
        CHECK_FALSE(d.moved);
        CHECK(c.user().alive >= 3);
        c.user().trace += "act;";
        if (c.user().throw_parent) {
            throw std::runtime_error{"parent"};
        }
        return a.id * 100 + b.id * 10 + d.id;
    };
    RULE(always_throw) { return first >> second; };
    ACT(always_throw) = [](auto&, peg::Span, ContinuationValue, ContinuationValue) -> int {
        throw std::runtime_error{"always"};
    };
    RULE(direct_list) { return first >> *(ch(',') >> first); };
    ACT(direct_list) = [](auto& c, peg::Span, std::vector<ContinuationValue> values) -> int {
        CHECK(values.capacity() == values.size());
        CHECK(c.user().alive >= static_cast<int>(values.size()));
        c.user().trace += "direct;";
        if (c.user().throw_parent) {
            throw std::runtime_error{"direct parent"};
        }
        return static_cast<int>(values.size());
    };
    PEG_START(root);
};

template<class Diag>
void check_continuation_success()
{
    peg::Context<char, ContinuationState, Diag> ordinary{"abc", ContinuationState{}};
    peg::Context<char, ContinuationState, Diag> captured{"abc", ContinuationState{}};
    auto tree = ContinuationProbe::parse_ast(ordinary);
    auto events = ContinuationProbe::parse_ast_capture(captured);
    REQUIRE(tree.has_value());
    REQUIRE(events.has_value());
    CHECK(*tree == 123);
    CHECK(*events == 123);
    CHECK(captured.mark() == ordinary.mark());
    CHECK(captured.user().moves == 3);
    for (auto* ctx : {&ordinary, &captured}) {
        CHECK(ctx->user().trace.find("fold1") < ctx->user().trace.find("fold2"));
        CHECK(ctx->user().trace.find("fold2") < ctx->user().trace.find("fold3"));
        CHECK(ctx->user().trace.find("fold3") < ctx->user().trace.find("act"));
        CHECK(ctx->user().trace.find("act") != std::string::npos);
        CHECK(ctx->user().alive == 0);
        CHECK(ctx->user().created == ctx->user().destroyed);
    }
}

TEST_CASE("capture: continuation sequence preserves value and lifetime order")
{
    check_continuation_success<peg::diag_full>();
    check_continuation_success<peg::diag_single>();
    check_continuation_success<peg::diag_none>();
}

template<class Diag>
void check_continuation_exceptions()
{
    for (int failing_part = 2; failing_part <= 4; ++failing_part) {
        peg::Context<char, ContinuationState, Diag> ctx{"abc", ContinuationState{}};
        ctx.user().throw_second = failing_part == 2;
        ctx.user().throw_third = failing_part == 3;
        ctx.user().throw_parent = failing_part == 4;
        CHECK_THROWS_AS(static_cast<void>(ContinuationProbe::parse_ast_capture(ctx)),
                        const std::runtime_error&);
        CHECK(ctx.user().alive == 0);
        CHECK(ctx.user().created == ctx.user().destroyed);
        CHECK(ctx.user().trace.find("fold2") != std::string::npos);
        CHECK((ctx.user().trace.find("fold3") != std::string::npos) == (failing_part != 2));
        CHECK((ctx.user().trace.find("act") != std::string::npos) == (failing_part == 4));

        ctx.user().throw_second = false;
        ctx.user().throw_third = false;
        ctx.user().throw_parent = false;
        ctx.reset(0);
        const auto result = ContinuationProbe::parse_ast_capture(ctx);
        REQUIRE(result.has_value());
        CHECK(*result == 123);
        CHECK(ctx.user().alive == 0);
        CHECK(ctx.user().created == ctx.user().destroyed);
    }
}

TEST_CASE("capture: continuation sequence exceptions release all folded values")
{
    check_continuation_exceptions<peg::diag_full>();
    check_continuation_exceptions<peg::diag_single>();
    check_continuation_exceptions<peg::diag_none>();

    peg::Context<char, ContinuationState> ctx{"abc", ContinuationState{}};
    CHECK_THROWS_AS(static_cast<void>(ContinuationProbe::parse_ast_capture(
                        ContinuationProbe::always_throw, ctx)),
                    const std::runtime_error&);
}

template<class Diag>
void check_direct_list_lifetimes()
{
    peg::Context<char, ContinuationState, Diag> ordinary{"a,a,a", ContinuationState{}};
    peg::Context<char, ContinuationState, Diag> captured{"a,a,a", ContinuationState{}};
    const auto tree = ContinuationProbe::parse_ast(ContinuationProbe::direct_list, ordinary);
    const auto events = ContinuationProbe::parse_ast_capture(ContinuationProbe::direct_list, captured);
    REQUIRE(tree.has_value());
    REQUIRE(events.has_value());
    CHECK(*tree == 3);
    CHECK(*events == 3);
    for (auto* ctx : {&ordinary, &captured}) {
        CHECK(ctx->user().trace.find("fold1") < ctx->user().trace.find("direct"));
        CHECK(ctx->user().trace.find("direct") != std::string::npos);
        CHECK(ctx->user().moves == 3);
        CHECK(ctx->user().alive == 0);
        CHECK(ctx->user().created == ctx->user().destroyed);
    }

    peg::Context<char, ContinuationState, Diag> throwing{"a,a,a", ContinuationState{}};
    throwing.user().throw_parent = true;
    CHECK_THROWS_AS(static_cast<void>(ContinuationProbe::parse_ast_capture(
                        ContinuationProbe::direct_list, throwing)),
                    const std::runtime_error&);
    CHECK(throwing.user().alive == 0);
    CHECK(throwing.user().created == throwing.user().destroyed);

    throwing.user().throw_parent = false;
    throwing.reset(0);
    const auto result = ContinuationProbe::parse_ast_capture(ContinuationProbe::direct_list,
                                                              throwing);
    REQUIRE(result.has_value());
    CHECK(*result == 3);
    CHECK(throwing.user().alive == 0);
    CHECK(throwing.user().created == throwing.user().destroyed);
}

TEST_CASE("capture: direct separated-list fold preserves post-order and exception lifetimes")
{
    check_direct_list_lifetimes<peg::diag_full>();
    check_direct_list_lifetimes<peg::diag_single>();
    check_direct_list_lifetimes<peg::diag_none>();
}

struct PEG_GRAMMAR(ContinuationListProbe, int)
{
    RULE(item, int) { return tok(digit); };
    ACT(item) = [](auto&, peg::Span, char value) -> int { return value - '0'; };
    RULE(root) { return item >> *(ch(',') >> item); };
    ACT(root) = [](auto& c, peg::Span, int first, std::vector<int> rest) -> int {
        c.user().trace = std::to_string(first) + ":";
        for (int value : rest) {
            c.user().trace += std::to_string(value);
        }
        return first * 100 + rest.at(0) * 10 + rest.at(1);
    };
    PEG_START(root);
};

TEST_CASE("capture: continuation separated list keeps first and reserved rest")
{
    peg::Context<char, ContinuationState, peg::diag_full> full{"1,2,3", ContinuationState{}};
    peg::Context<char, ContinuationState, peg::diag_single> single{"1,2,3", ContinuationState{}};
    peg::Context<char, ContinuationState, peg::diag_none> none{"1,2,3", ContinuationState{}};
    const auto a = ContinuationListProbe::parse_ast_capture(full);
    const auto b = ContinuationListProbe::parse_ast_capture(single);
    const auto c = ContinuationListProbe::parse_ast_capture(none);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    REQUIRE(c.has_value());
    CHECK(*a == 123);
    CHECK(*b == 123);
    CHECK(*c == 123);
    CHECK(full.user().trace == "1:23");
    CHECK(single.user().trace == "1:23");
    CHECK(none.user().trace == "1:23");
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

TEST_CASE("capture: diag_none preserves recognition and fold without recording expectations")
{
    const std::string input{"aa"};
    peg::Context<char, Events, peg::diag_none> ctx{input, Events{}};
    const auto result = CaptureActions::parse_ast_capture(ctx);
    REQUIRE(result.has_value());
    CHECK(*result == 3);
    CHECK(ctx.user().actions == std::vector<char>{'a', 'a', 'p', 'r'});
    CHECK(ctx.mark() == input.size());
    CHECK_FALSE(ctx.has_error());
    CHECK(ctx.expected().empty());
    CHECK_FALSE(ctx.take_error().has_value());
    CHECK_FALSE(ctx.keeps_failure_at(0));

    int produced = 0;
    ctx.record_failure_lazy(0, [&]() -> peg::ExpectedItem {
        ++produced;
        return {peg::ExpectedKind::Literal, "x"};
    });
    CHECK(produced == 0);

    const std::string invalid{"a"};
    peg::Context<char, Events, peg::diag_none> failed{invalid, Events{}};
    CHECK_FALSE(CaptureActions::parse_ast_capture(failed).has_value());
    CHECK(failed.user().actions.empty());
    CHECK_FALSE(failed.has_error());
    CHECK(failed.expected().empty());
}

TEST_CASE("capture: recognition-only parsing preserves diagnostics and runs no action")
{
    const std::string input{"aa"};
    peg::Context<char, Events> ctx{input, Events{}};
    CHECK(CaptureActions::recognize_capture(ctx));
    CHECK(ctx.mark() == input.size());
    CHECK(ctx.user().actions.empty());
    ctx.reset(0);
    const auto result = CaptureActions::parse_ast_capture(ctx);
    REQUIRE(result.has_value());
    CHECK(*result == 3);
    CHECK(ctx.user().actions == std::vector<char>{'a', 'a', 'p', 'r'});

    const auto check_failure = []<class Diag> {
        const std::string invalid{"a"};
        peg::Context<char, Events, Diag> ordinary{invalid, Events{}};
        peg::Context<char, Events, Diag> capture{invalid, Events{}};
        const bool expected = CaptureActions::parse(ordinary);
        const bool actual = CaptureActions::recognize_capture(capture);
        CHECK(actual == expected);
        CHECK(capture.mark() == ordinary.mark());
        CHECK(capture.user().actions.empty());
        const auto reference = ordinary.take_error();
        const auto error = capture.take_error();
        REQUIRE(reference.has_value() == error.has_value());
        if (reference) {
            CHECK(error->position() == reference->position());
            CHECK(std::ranges::equal(error->expected(), reference->expected()));
        }
    };
    check_failure.operator()<peg::diag_full>();
    check_failure.operator()<peg::diag_single>();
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
