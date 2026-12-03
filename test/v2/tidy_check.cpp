// tidy_check.cpp (v2) - dedicated translation unit for clang-tidy analysis.
//
// Same role as test/tidy_check.cpp, for the v2 engine kernel: a TU that pulls
// in every v2 header through the umbrella include. It is NOT a test (no
// assertions, not registered with ctest). It lives in its own TU because no
// translation unit may include both the v1 and the v2 headers while the two
// coexist (docs/DESIGN.md section 9).
//
// The headers are all templates, and several checks only look at instantiated
// code, so the grammar below touches most of the surface: rules in no
// particular order, left recursion, the skipper, a label, both kinds of
// recovery spec, lexeme, cut, the value-producing leaves, a matcher, and two
// element types.

#include "peglib/v2/peglib.h"

namespace
{

// Consumes two elements when there are two to take.
constexpr auto take_two = [](auto& ctx, peg::Span at) -> std::optional<peg::Span> {
    if (ctx.input_size() - at.start >= 2) {
        return peg::Span{at.start, at.start + 2};
    }
    return std::nullopt;
};

constexpr auto is_semicolon = [](char c) {
    return c == ';';
};

PEG_GRAMMAR(TidyProbe, void)
{
    RULE(line)
    {
        return (sum >> cut >> ';') | sum;
    };
    RULE(number)
    {
        return +digit;
    };
    RULE(sum)
    {
        return number >> *('+' >> number);
    };
    RULE(expr)
    {
        return (expr >> '-' >> number) | number; // left-recursive
    };
    RULE(word)
    {
        return lexeme(alpha >> *alnum);
    };
    RULE(item, peg::Span)
    {
        return tok_lit("..") | matcher(take_two);
    };
    RULE(ws)
    {
        return *blank;
    };
    PEG_SKIPPER(ws);
    PEG_LABEL(word, "word");
    PEG_RECOVER(line, peg::sync_set({';'}));
    PEG_RECOVER(item, peg::recover_predicate(is_semicolon));
    PEG_START(line);
};

void probe(const std::string& input)
{
    peg::Context ctx{input};
    static_cast<void>(TidyProbe::parse(ctx));
    static_cast<void>(TidyProbe::parse(TidyProbe::expr, ctx));
    static_cast<void>(TidyProbe::parse_tree(TidyProbe::item, ctx));
    static_cast<void>(ctx.take_error());
    static_cast<void>(ctx.take_diagnostics());
}

// The same grammar over another element type (the rules whose leaves are not
// bound to char).
void probe_wide(std::wstring_view input)
{
    peg::Context ctx{input};
    static_cast<void>(TidyProbe::parse(TidyProbe::expr, ctx));
}

} // namespace

int main()
{
    try {
        probe("1 + 2; ..");
        probe_wide(L"7-3");
        return 0;
    } catch (...) {
        return 1;
    }
}
