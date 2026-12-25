// Context<char32_t>: a grammar over Unicode code points. The element type
// comes from the input; the leaves compare ASCII literally and report a code
// point in full. Typed Actions compute numeric values over char or char32_t.
#include "doctest.h"

#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include "support.hpp"

struct PEG_GRAMMAR(U32)
{
    RULE(hello) { return lit("hello"); };
    RULE(cjk) { return ch(U'中'); };
    RULE(a) { return ch(U'a'); };
    RULE(word) { return alpha >> *alnum >> ch(U' '); };
    PEG_START(hello);
};

struct PEG_GRAMMAR(NumText)
{
    RULE(number, char32_t) { return +tok(digit); };
    RULE(sum, char32_t) { return number >> *(ch(U'+') >> number); };
    PEG_START(sum);
};

struct NumTextActions
{
    struct NumReducer
    {
        using result_type = char32_t;
        template<class Digits>
        char32_t operator()(peg::Span, const Digits& digits) const
        {
            char32_t v = 0;
            for (auto d : digits) {
                v = static_cast<char32_t>(v * 10 + (d - U'0'));
            }
            return v;
        }
    };
    struct SumReducer
    {
        using result_type = char32_t;
        char32_t operator()(peg::Span, char32_t first, std::vector<char32_t> rest) const
        {
            for (char32_t v : rest) {
                first = static_cast<char32_t>(first + v);
            }
            return first;
        }
    };
    NumReducer reducer(NumText::number_tag) { return {}; }
    SumReducer reducer(NumText::sum_tag) { return {}; }
};

namespace
{

std::string literal_text(const std::optional<peg::Diagnostic>& diag)
{
    REQUIRE(diag.has_value());
    for (const peg::ExpectedItem& item : diag->expected()) {
        if (item.kind == peg::ExpectedKind::Literal) {
            return item.text;
        }
    }
    return {};
}

} // namespace

TEST_CASE("char32: a literal matches a u32string")
{
    const std::u32string in{U"hello"};
    peg::Context ctx{in};
    CHECK(U32::recognize(ctx));
    CHECK(ctx.ended());
    peg::Context parse_ctx{in};
    CHECK(static_cast<bool>(U32::parse(parse_ctx)));
}

TEST_CASE("char32: a code point leaf matches, and the named leaves work")
{
    {
        const std::u32string in{U"中"};
        peg::Context ctx{in};
        CHECK(U32::recognize(U32::cjk, ctx));
        CHECK(ctx.ended());
    }
    {
        const std::u32string in{U"ab1 "};
        peg::Context ctx{in};
        CHECK(U32::recognize(U32::word, ctx));
        CHECK(ctx.ended());
    }
}

TEST_CASE("char32: a failure reports the code point in full, not a truncated byte")
{
    const std::u32string in{U"x"};
    peg::Context ctx{in};
    CHECK_FALSE(U32::recognize(U32::cjk, ctx));
    // U+4E2D narrowed to char would read \x2D.
    CHECK(literal_text(ctx.take_error()) == "'\\U00004E2D'");
}

TEST_CASE("char32: a printable ASCII code point reports as itself")
{
    const std::u32string in{U"x"};
    peg::Context ctx{in};
    CHECK_FALSE(U32::recognize(U32::a, ctx));
    CHECK(literal_text(ctx.take_error()) == "'a'");
}

TEST_CASE("char32: one grammar over char and over char32_t input")
{
    NumTextActions actions;
    {
        std::string in{"12+30"};
        peg::Context ctx{in};
        auto sum = NumText::parse(ctx, actions);
        static_assert(std::is_same_v<decltype(sum), std::optional<char32_t>>);
        REQUIRE(sum.has_value());
        CHECK(*sum == 42);
        CHECK(ctx.ended());
    }
    {
        std::u32string in{U"7+8"};
        peg::Context ctx{in};
        auto sum = NumText::parse(ctx, actions);
        REQUIRE(sum.has_value());
        CHECK(*sum == 15);
        CHECK(ctx.ended());
    }
    {
        std::string in{"12+30"};
        peg::Context ctx{in};
        CHECK(NumText::recognize(ctx));
        CHECK(ctx.ended());
    }
}
