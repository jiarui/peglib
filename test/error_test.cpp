// Error tracking on the v2 engine: the expected set, furthest-failure
// semantics, Diagnostic formatting, ParseError, and the multi-diagnostic
// channel. Ported from the v1 error_test.cpp.
#include "doctest.h"

#include <algorithm>
#include <string>
#include <string_view>

#include "support.hpp"

struct PEG_GRAMMAR(ErrG, void)
{
    RULE(anon) { return ch('x'); };
    RULE(MyRule) { return ch('x'); };
    RULE(alt) { return ch('a') | ch('b'); };
    PEG_LABEL(MyRule, "a specific thing");
    PEG_START(anon);
};

TEST_CASE("error-escape-char-printable")
{
    CHECK(peg::escape_char_for_expected('a') == "'a'");
    CHECK(peg::escape_char_for_expected('Z') == "'Z'");
    CHECK(peg::escape_char_for_expected('0') == "'0'");
    CHECK(peg::escape_char_for_expected(' ') == "' '");
    CHECK(peg::escape_char_for_expected('\\') == "'\\\\'");
    CHECK(peg::escape_char_for_expected('\'') == "'\\''");
}

TEST_CASE("error-escape-char-control")
{
    CHECK(peg::escape_char_for_expected('\t') == "'\\t'");
    CHECK(peg::escape_char_for_expected('\n') == "'\\n'");
    CHECK(peg::escape_char_for_expected('\r') == "'\\r'");
    // Non-printable: hex form
    CHECK(peg::escape_char_for_expected('\x01') == "'\\x01'");
    CHECK(peg::escape_char_for_expected('\xFF') == "'\\xFF'");
    // Wider elements print the whole code point
    CHECK(peg::escape_char_for_expected(U'\u00e9') == "'\\U000000E9'");
}

TEST_CASE("error-escape-string")
{
    CHECK(peg::escape_string_for_expected("abc") == "\"abc\"");
    CHECK(peg::escape_string_for_expected("a\tb") == "\"a\\tb\"");
    CHECK(peg::escape_string_for_expected("a\"b") == "\"a\\\"b\"");
    // Use string concatenation to avoid greedy hex escape parsing
    CHECK(peg::escape_string_for_expected("a\x01"
                                          "b") == "\"a\\x01b\"");
    CHECK(peg::escape_string_for_expected(std::u32string(U"ab")) == "\"ab\"");
}

TEST_CASE("error-context-record-failure-basic")
{
    std::string input = "hello";
    peg::Context ctx{input};

    CHECK_FALSE(ctx.has_error());

    ctx.record_failure(2, peg::ExpectedItem{peg::ExpectedKind::Literal, "'x'"});
    CHECK(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 2);
    CHECK(ctx.expected().size() == 1);
    CHECK(ctx.expected().begin()->text == "'x'");
}

TEST_CASE("error-context-record-failure-furthest-wins")
{
    std::string input = "hello";
    peg::Context ctx{input};

    ctx.record_failure(2, peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"});
    ctx.record_failure(5, peg::ExpectedItem{peg::ExpectedKind::Literal, "'b'"});
    CHECK(ctx.furthest_failure_pos() == 5);
    CHECK(ctx.expected().size() == 1);
    CHECK(ctx.expected().begin()->text == "'b'");
}

TEST_CASE("error-context-record-failure-earlier-ignored")
{
    std::string input = "hello";
    peg::Context ctx{input};

    ctx.record_failure(5, peg::ExpectedItem{peg::ExpectedKind::Literal, "'b'"});
    ctx.record_failure(2, peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"});
    CHECK(ctx.furthest_failure_pos() == 5);
    CHECK(ctx.expected().size() == 1);
    CHECK(ctx.expected().begin()->text == "'b'");
}

TEST_CASE("error-context-record-failure-same-pos-accumulates")
{
    std::string input = "hello";
    peg::Context ctx{input};

    ctx.record_failure(3, peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"});
    ctx.record_failure(3, peg::ExpectedItem{peg::ExpectedKind::Literal, "'b'"});
    ctx.record_failure(3, peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"}); // dup
    CHECK(ctx.furthest_failure_pos() == 3);
    CHECK(ctx.expected().size() == 2); // deduped
}

TEST_CASE("error-context-take-error")
{
    std::string input = "hello";
    peg::Context ctx{input};

    ctx.record_failure(1, peg::ExpectedItem{peg::ExpectedKind::RuleName, "MyRule"});
    auto err = ctx.take_error();
    REQUIRE(err.has_value());
    CHECK(err->position() == 1);
    CHECK(err->expected().size() == 1);
    CHECK(err->expected().begin()->kind == peg::ExpectedKind::RuleName);

    // After take_error, the context should be clean
    CHECK_FALSE(ctx.has_error());
    CHECK_FALSE(ctx.take_error().has_value());
}

// A report comes of running rules, and a memo hit replays their summaries.
// Taking the report leaves the memo intact: a later parse on the same Context
// can answer from cache and still report what the cached rules tried.
struct PEG_GRAMMAR(ErrNested, void)
{
    RULE(expr) { return alpha >> '=' >> digit; };
    RULE(stat) { return expr >> ';' >> eof; };
    PEG_LABEL(stat, "a statement");
    PEG_START(stat);
};

TEST_CASE("error-a-later-parse-on-the-same-context-reports-again")
{
    std::string input = "= 5";
    peg::Context ctx{input};
    REQUIRE_FALSE(ErrNested::parse(ErrNested::expr, ctx));
    const auto first = ctx.take_error();
    REQUIRE(first.has_value());
    CHECK(ctx.memo_count() != 0); // taking a report no longer invalidates the memo

    ctx.reset(0);
    REQUIRE_FALSE(ErrNested::parse(ErrNested::expr, ctx));
    const auto second = ctx.take_error();
    REQUIRE(second.has_value());
    CHECK(second->position() == first->position());
    CHECK(std::ranges::equal(second->expected(), first->expected()));
}

TEST_CASE("error-rules-parsed-before-an-enclosing-one-do-not-hide-what-they-expected")
{
    // expr fails at the digit. stat, parsed after it on the same Context,
    // used to find that failure in the memo, to run nothing below itself,
    // and to report its own label at the start, where a fresh Context
    // reports the digit.
    std::string input = "x=;";
    peg::Context ctx{input};
    REQUIRE_FALSE(ErrNested::parse(ErrNested::expr, ctx));
    REQUIRE(ctx.take_error().has_value());

    ctx.reset(0);
    REQUIRE_FALSE(ErrNested::parse(ctx));
    const auto err = ctx.take_error();
    REQUIRE(err.has_value());

    peg::Context fresh{input};
    REQUIRE_FALSE(ErrNested::parse(fresh));
    const auto reference = fresh.take_error();
    REQUIRE(reference.has_value());
    CHECK(err->position() == 2);
    CHECK(err->position() == reference->position());
    CHECK(std::ranges::equal(err->expected(), reference->expected()));
}

namespace
{

bool mentions(const peg::Diagnostic& d, std::string_view text)
{
    return std::ranges::any_of(d.expected(), [&](const auto& item) { return item.text == text; });
}

// Inside the operand of !e nothing is expected: what it tries there is what
// the grammar forbids.
struct PEG_GRAMMAR(ErrNot, void)
{
    RULE(keyword) { return lit("if") | lit("then") | lit("else"); };
    RULE(name) { return !keyword >> alpha >> *alnum; };
    PEG_START(name);
};

// A rule tried inside a !e operand computes a complete local summary, but the
// quiet caller does not absorb it. A later loud memo hit replays that summary.
struct PEG_GRAMMAR(ErrNotMemo, void)
{
    RULE(num) { return +digit; };
    RULE(ident) { return +alpha; };
    RULE(pair) { return num >> num; };
    RULE(one) { return (num >> '!') | num; };
    RULE(s) { return (!num >> ident) | pair; };
    RULE(t) { return (!one >> ident) | (one >> one); };
    PEG_START(s);
};

struct OwnedPeak
{
    std::size_t most = 0;
};

struct CustomFailureLeaf
{
    using is_peg = void;
    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        ctx.record_failure(ctx.mark(),
                           peg::ExpectedItem{peg::ExpectedKind::Literal,
                                             "'custom " + std::to_string(ctx.mark()) + "'"});
        ctx.user().most = std::max(ctx.user().most, ctx.expectation_set_count());
        return {false, nullptr};
    }
};
inline constexpr CustomFailureLeaf custom_failure{};

struct PEG_GRAMMAR(ErrOwned, void)
{
    RULE(item) { return custom_failure | ch('x'); };
    RULE(s) { return *item >> eof; };
    PEG_START(s);
};

struct PEG_GRAMMAR(ErrBuiltin, void)
{
    RULE(item) { return (ch('y') | rng('0', '9')) | lit("x"); };
    RULE(s) { return *item >> eof; };
    PEG_START(s);
};

} // namespace

TEST_CASE("error-nothing-is-expected-from-the-operand-of-a-not-predicate")
{
    {
        const std::string input = "= 5";
        peg::Context ctx{input};
        REQUIRE_FALSE(ErrNot::parse(ctx));
        const auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 0);
        CHECK(err->expected().size() == 2); // the letter a name starts with, and the rule
        CHECK(mentions(*err, "<letter>"));
        CHECK(mentions(*err, "name"));
    }
    {
        // A keyword is not a name, and nothing but a name was tried for one.
        const std::string input = "if x";
        peg::Context ctx{input};
        REQUIRE_FALSE(ErrNot::parse(ctx));
        const auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->expected().size() == 1);
        CHECK(mentions(*err, "name"));
    }
}

TEST_CASE("error-a-rule-tried-inside-a-not-predicate-is-expected-outside-one")
{
    {
        // num failed inside !num, where nothing is expected. pair tries it
        // again: what num expects is part of what was expected here.
        const std::string input = "= ";
        peg::Context ctx{input};
        REQUIRE_FALSE(ErrNotMemo::parse(ErrNotMemo::s, ctx));
        const auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 0);
        CHECK(mentions(*err, "<digit>"));
        CHECK(mentions(*err, "pair"));
    }
    {
        // one matched inside !one, without the '!' its first number wanted.
        // t tries it again, and that is expected where t fails.
        const std::string input = "12x";
        peg::Context ctx{input};
        REQUIRE_FALSE(ErrNotMemo::parse(ErrNotMemo::t, ctx));
        const auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 2);
        CHECK(mentions(*err, "'!'"));
    }
}

TEST_CASE("error-owned-expectations-survive-memo-eviction-and-collection")
{
    const std::string input(4096, 'x');
    peg::Context<char, OwnedPeak> ctx{input, OwnedPeak{}};
    ctx.memo_limit(0);
    REQUIRE(ErrOwned::parse(ctx));
    CHECK(ctx.user().most >= 65); // Distinct texts cross the collection threshold.
    CHECK(ctx.user().most < 128);
    CHECK(ctx.expectation_set_count() < 128);
    const auto err = ctx.take_error();
    REQUIRE(err.has_value());
    CHECK(err->position() == input.size());
    CHECK(mentions(*err, "'custom 4096'"));
}

// Built-in expectations reuse the same values at every input position, so
// their storage is bounded even before collection.
TEST_CASE("error-built-in-expectation-storage-is-independent-of-input-length")
{
    const std::string input(4096, 'x');
    peg::Context ctx{input};
    ctx.memo_limit(0);
    REQUIRE(ErrBuiltin::parse(ctx));
    CHECK(ctx.expectation_set_count() < 64);
    const auto err = ctx.take_error();
    REQUIRE(err.has_value());
    CHECK(err->position() == input.size());
    CHECK(mentions(*err, "'y'"));
}

// Nothing is expected from the skipper either: that there is no blank here
// is not something a failure offers. README's first grammar.
struct PEG_GRAMMAR(ErrSkip, void)
{
    RULE(ws) { return *blank; };
    PEG_SKIPPER(ws);
    RULE(assign) { return alpha >> '=' >> digit >> eof; };
    PEG_LABEL(assign, "an assignment");
    PEG_START(assign);
};

TEST_CASE("error-nothing-is-expected-from-the-skipper")
{
    {
        const std::string input = "x = ?";
        peg::Context ctx{input};
        REQUIRE_FALSE(ErrSkip::parse(ctx));
        const auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 4);
        CHECK(err->expected().size() == 1); // the digit, and not the blank
        CHECK(mentions(*err, "<digit>"));
    }
    {
        const std::string input = "= 5";
        peg::Context ctx{input};
        REQUIRE_FALSE(ErrSkip::parse(ctx));
        const auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK_FALSE(mentions(*err, "<blank>"));
        CHECK(err->expected().size() == 2); // an assignment, and the letter
        CHECK(mentions(*err, "an assignment"));
        CHECK(mentions(*err, "<letter>"));
    }
}

TEST_CASE("error-terminal-records-expected-on-failure")
{
    std::string input = "abc";
    peg::Context ctx{input};

    CHECK_FALSE(ErrG::parse(ErrG::anon, ctx));
    CHECK(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 0);
    // Both the literal 'x' (from the leaf) and the rule name "anon" appear.
    CHECK(ctx.expected().size() == 2);
    bool found_literal = false;
    bool found_rule = false;
    for (const auto& item : ctx.expected()) {
        if (item.kind == peg::ExpectedKind::Literal && item.text == "'x'") {
            found_literal = true;
        }
        if (item.kind == peg::ExpectedKind::RuleName && item.text == "anon") {
            found_rule = true;
        }
    }
    CHECK(found_literal);
    CHECK(found_rule);
}

TEST_CASE("error-named-rule-records-rulename-on-failure")
{
    std::string input = "abc";
    peg::Context ctx{input};

    CHECK_FALSE(ErrG::parse(ErrG::MyRule, ctx));
    // The rule has a label: it takes priority over the name.
    bool found_label = false;
    bool found_rule_name = false;
    for (const auto& item : ctx.expected()) {
        found_label |= item.kind == peg::ExpectedKind::RuleLabel && item.text == "a specific thing";
        found_rule_name |= item.kind == peg::ExpectedKind::RuleName;
    }
    CHECK(found_label);
    CHECK_FALSE(found_rule_name);
}

TEST_CASE("error-alternatives-accumulate-expected")
{
    // Two leaves in an alternation, both fail at the same position: two
    // expected items.
    std::string input = "x";
    peg::Context ctx{input};

    CHECK_FALSE(ErrG::parse(ErrG::alt, ctx));
    CHECK(ctx.has_error());
    bool found_a = false;
    bool found_b = false;
    for (const auto& item : ctx.expected()) {
        found_a |= item.text == "'a'";
        found_b |= item.text == "'b'";
    }
    CHECK(found_a);
    CHECK(found_b);
}

TEST_CASE("error-diagnostic-format")
{
    std::string_view src = "first line\nsecond line\nthird";
    peg::SourceMap map{src};

    {
        peg::Diagnostic diag{7,
                             {peg::ExpectedItem{peg::ExpectedKind::Literal, "'x'"},
                              peg::ExpectedItem{peg::ExpectedKind::Literal, "'y'"}}};
        std::string msg = diag.format(map, "test.lua");
        // Position 7 is on line 1, column 8
        CHECK(msg == "test.lua:1:8: error: expected 'x' or 'y'");
    }

    {
        // Position 12 is on line 2, column 2
        peg::Diagnostic diag{12, {peg::ExpectedItem{peg::ExpectedKind::RuleName, "Name"}}};
        std::string msg = diag.format(map, "file.lua");
        CHECK(msg == "file.lua:2:2: error: expected Name");
    }

    {
        // Empty expected set
        peg::Diagnostic diag{0, {}};
        std::string msg = diag.format(map, "f.lua");
        CHECK(msg == "f.lua:1:1: error: unexpected input");
    }
}

TEST_CASE("error-parseerror-exception-construct")
{
    peg::ParseError err{5, {peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"}}};
    CHECK(err.position() == 5);
    CHECK(err.expected().size() == 1);

    // what() should mention the offset
    std::string what = err.what();
    CHECK(what.find("offset 5") != std::string::npos);
    CHECK(what.find("'a'") != std::string::npos);

    // Convert to Diagnostic
    peg::Diagnostic diag = err.to_diagnostic();
    CHECK(diag.position() == 5);
    CHECK(diag.expected().size() == 1);
}

TEST_CASE("error-parseerror-exception-thrown-and-caught")
{
    peg::ExpectedSet expected = {
        peg::ExpectedItem{peg::ExpectedKind::RuleName, "Numeral"},
        peg::ExpectedItem{peg::ExpectedKind::RuleName, "Name"},
    };
    bool caught = false;
    try {
        throw peg::ParseError{10, expected};
    } catch (const peg::ParseError& e) {
        caught = true;
        CHECK(e.position() == 10);
        CHECK(e.expected().size() == 2);
    }
    CHECK(caught);
}

TEST_CASE("error-parseerror-caught-as-runtime-error")
{
    // ParseError derives from std::runtime_error, so catching by base works.
    bool caught = false;
    try {
        throw peg::ParseError{3, {peg::ExpectedItem{peg::ExpectedKind::Literal, "'x'"}}};
    } catch (const std::runtime_error& e) {
        caught = true;
        CHECK(std::string(e.what()).find("offset 3") != std::string::npos);
    }
    CHECK(caught);
}

struct PEG_GRAMMAR(CutProbe, void)
{
    RULE(r) { return commit('x' >> cut >> 'y') | 'a'; };
    PEG_START(r);
};

TEST_CASE("error-parseerror-is-swallowed-at-the-entry")
{
    // Inside the engine, Abort is the cut-commitment result; parse entries
    // turn it into false. User code sees false plus take_error(), not an exception.
    const std::string committed = "xz"; // 'x' matched, cut, then 'y' expected
    peg::Context ctx{committed};
    CHECK_NOTHROW(CutProbe::parse(CutProbe::r, ctx));
    CHECK_FALSE(CutProbe::parse(CutProbe::r, ctx));
    auto err = ctx.take_error();
    REQUIRE(err.has_value());
    CHECK(err->position() == 1);
    CHECK(ctx.lr_top() == nullptr);

    // Without the cut committing, the second branch is reached as usual.
    const std::string plain = "a";
    peg::Context ctx2{plain};
    CHECK(CutProbe::parse(CutProbe::r, ctx2));
    CHECK(ctx2.mark() == 1);
}
