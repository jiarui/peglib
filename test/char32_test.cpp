// Context<char32_t>: a grammar over Unicode code points, ported from v1's
// char32_smoke_test.cpp. The element type comes from the input; the leaves
// compare ASCII literally and report a code point in full.
#include "doctest.h"

#include <optional>
#include <string>
#include <type_traits>

#include "support.hpp"

struct PEG_GRAMMAR(U32, void)
{
    RULE(hello) { return lit("hello"); };
    RULE(cjk) { return ch(U'\u4E2D'); };
    RULE(a) { return ch(U'a'); };
    RULE(word) { return lexeme(alpha >> *alnum) >> ch(U' '); };
    PEG_START(hello);
};

// A grammar type does not know its element type: the same rules parse a
// char string and a u32string. (An action that reads tok's elements takes
// them generically: they are char here and char32_t there.)
struct PEG_GRAMMAR(NumText, char32_t)
{
    RULE(number) { return lexeme(+tok(digit)); };
    ACT(number) = [](auto&, peg::Span, auto digits) -> char32_t {
        char32_t v = 0;
        for (auto d : digits) {
            v = static_cast<char32_t>(v * 10 + (d - '0'));
        }
        return v;
    };
    RULE(sum) { return number >> +(ch(U'+') >> number); };
    ACT(sum) = [](auto&, peg::Span, char32_t first, std::vector<char32_t> rest) -> char32_t {
        for (char32_t v : rest) {
            first = static_cast<char32_t>(first + v);
        }
        return first;
    };
    PEG_START(sum);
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
    CHECK(U32::parse(ctx));
    CHECK(ctx.ended());
}

TEST_CASE("char32: a code point leaf matches, and the named leaves work")
{
    {
        const std::u32string in{U"\u4E2D"};
        peg::Context ctx{in};
        CHECK(U32::parse(U32::cjk, ctx));
        CHECK(ctx.ended());
    }
    {
        const std::u32string in{U"ab1 "};
        peg::Context ctx{in};
        CHECK(U32::parse(U32::word, ctx));
        CHECK(ctx.ended());
    }
}

TEST_CASE("char32: a failure reports the code point in full, not a truncated byte")
{
    const std::u32string in{U"x"};
    peg::Context ctx{in};
    CHECK_FALSE(U32::parse(U32::cjk, ctx));
    // U+4E2D narrowed to char would read \x2D.
    CHECK(literal_text(ctx.take_error()) == "'\\U00004E2D'");
}

TEST_CASE("char32: a printable ASCII code point reports as itself")
{
    const std::u32string in{U"x"};
    peg::Context ctx{in};
    CHECK_FALSE(U32::parse(U32::a, ctx));
    CHECK(literal_text(ctx.take_error()) == "'a'");
}

TEST_CASE("char32: one grammar over char and over char32_t input")
{
    // Result type char32_t: a char input's digits widen; a u32string's are
    // already code points.
    CHECK(NumText::parse_string("12+30"));
    {
        const std::string in{"12+30"};
        peg::Context ctx{in};
        auto sum = NumText::parse_ast(ctx);
        static_assert(std::is_same_v<decltype(sum), std::optional<char32_t>>);
        REQUIRE(sum.has_value());
        CHECK(*sum == 42);
    }
    {
        const std::u32string in{U"7+8"};
        peg::Context ctx{in};
        auto sum = NumText::parse_ast(ctx);
        REQUIRE(sum.has_value());
        CHECK(*sum == 15);
        CHECK(ctx.ended());
    }
}
