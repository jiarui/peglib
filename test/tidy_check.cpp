// tidy_check.cpp - dedicated translation unit for clang-tidy analysis.
//
// A TU that pulls in every library header through the umbrella include. It
// is NOT a test (no assertions, not registered with ctest): it exists so
// that clang-tidy has a TU to analyze (CMakeLists.txt,
// PEGLIB_ENABLE_CLANG_TIDY). Running the executable is a smoke test at most.
//
// The headers are all templates, and several checks only look at instantiated
// code, so the grammar below touches most of the surface: rules in no
// particular order, left recursion, the skipper, a label, every kind of
// recovery spec, lexeme, cut, the value-producing leaves, a matcher, and
// three element types. A second grammar carries the value side: ACT,
// parse_ast and to_dot; a third is a token stream, where sync_set matches by
// the token's .id, a predicate takes the element as a generic lambda or a
// function pointer, and a token leaf is named.

#include "peglib.h"
// R0-R2: experimental RecognitionTable headers are opt-in via peglib/parse.h
// and reach CI clang-tidy through this dedicated TU, not through peglib.h.
#include "peglib/parse.h"

#include <optional>
#include <string>
#include <vector>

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

struct PEG_GRAMMAR(TidyProbe, void)
{
    RULE(line) { return commit(sum >> cut >> ';') | sum; };
    RULE(number) { return +digit; };
    RULE(sum) { return number >> *('+' >> number); };
    RULE(expr)
    {
        return (expr >> '-' >> number) | number; // left-recursive
    };
    RULE(word) { return lexeme(alpha >> *alnum); };
    RULE(item, peg::Span) { return tok_lit("..") | matcher(take_two); };
    RULE(ws) { return *blank; };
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

struct Value
{
    int n = 0;
};

// The value side: a rule's ACT over its body's results, a sequence that
// collapses to a tuple, an optional child, and a recovered match.
struct PEG_GRAMMAR(TidyValues, Value)
{
    RULE(number) { return +digit; };
    ACT(number) = [](auto& ctx, peg::Span sp) -> Value {
        return Value{std::stoi(ctx.slice(sp))};
    };
    RULE(sum) { return number >> *('+' >> number); };
    ACT(sum) = [](auto&, peg::Span, Value first, const std::vector<Value>& rest) -> Value {
        for (const Value& v : rest) {
            first.n += v.n;
        }
        return first;
    };
    RULE(line) { return sum >> -(';' >> sum) >> eof; };
    ACT(line) = [](auto&, peg::Span, Value first, std::optional<Value> second) -> Value {
        return second.has_value() ? Value{first.n + second->n} : first;
    };
    PEG_RECOVER(line, peg::sync_set({';'}));
    PEG_START(line);
};

void probe_values(const std::string& input)
{
    peg::Context ctx{input};
    static_cast<void>(TidyValues::parse_ast(ctx));
    static_cast<void>(TidyValues::parse_ast(TidyValues::sum, ctx));
    static_cast<void>(TidyValues::to_dot());
    static_cast<void>(TidyValues::to_dot(TidyValues::number));
    static_cast<void>(ctx.take_diagnostics());
}

// A token stream, numbered 1 = a number and 3 = the end of an item. The
// stream ends where the input ends: there is no EOF token in it.
struct TidyToken
{
    int id;
};

constexpr bool token_is_end(const TidyToken& t)
{
    return t.id == 3;
}

struct PEG_GRAMMAR(TidyTokens, void)
{
    RULE(items) { return *(number >> end); };
    RULE(number) { return peg::tok_is<TidyToken, int>{1, "a number"}; };
    RULE(end) { return peg::tok_is<TidyToken, int>{3}; };
    PEG_RECOVER(number, peg::sync_set({3}));
    PEG_RECOVER(items, peg::recover_predicate([](const auto& t) { return t.id == 3; }));
    PEG_RECOVER(end, peg::recover_predicate(&token_is_end));
    PEG_START(items);
};

void probe_tokens()
{
    const std::vector<TidyToken> tokens{TidyToken{1}, TidyToken{3}, TidyToken{9}, TidyToken{3}};
    peg::Context ctx{tokens};
    static_cast<void>(TidyTokens::parse(ctx));
    static_cast<void>(ctx.take_error());
    static_cast<void>(ctx.take_diagnostics());
}

} // namespace

int main()
{
    try {
        probe("1 + 2; ..");
        probe_wide(L"7-3");
        probe_values("12+30;7");
        probe_tokens();
        return 0;
    } catch (...) {
        return 1;
    }
}
