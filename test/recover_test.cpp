// Error recovery on the v2 engine (PEG_RECOVER).
//
// When a rule with a recovery spec fails (and no cut is committed), it scans
// forward to the next sync element, records a diagnostic at the failure
// position, consumes the sync element, and reports success with a recovered
// marker node. Parsing continues - one malformed construct does not abort the
// whole file.
//
// Ported from the v1 recover_test.cpp. What changed: a recovered match is a
// marker node (DESIGN.md I3), not a null tree, so a parent never misses a
// child; and there is one way to attach a spec (PEG_RECOVER), not two.
#include "doctest.h"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "support.hpp"

struct PEG_GRAMMAR(Rec, void)
{
    RULE(digit_r) { return rng('0', '9'); };
    RULE(two) { return digit_r >> digit_r; };
    RULE(ab) { return ('a' >> cut >> 'b') | 'c'; };
    RULE(all) { return rng('0', '9'); };
    RULE(pred_r) { return rng('0', '9'); };
    PEG_RECOVER(digit_r, peg::sync_set({';'}));
    PEG_RECOVER(two, peg::sync_set({';'}, "digit"));
    PEG_RECOVER(ab, peg::sync_set({';'}));
    PEG_RECOVER(all, peg::recover_eof());
    PEG_RECOVER(pred_r, peg::recover_predicate([](char c) { return c == ';' || c == '\n'; }));
    PEG_LABEL(digit_r, "digit");
    PEG_START(digit_r);
};

// ---------------------------------------------------------------------------
// Basic recovery: rule fails, scanner skips to the sync element, parsing
// continues.
// ---------------------------------------------------------------------------
TEST_CASE("recover-basic-resync-to-semicolon")
{
    std::string input = "abc;";
    peg::Context ctx{input};
    CHECK(Rec::parse(Rec::digit_r, ctx));
    CHECK(ctx.mark() == 4); // just past the sync element ';'
    auto diags = ctx.take_diagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].position() == 0);
    // The spec carries no label: the diagnostic uses the rule's own label.
    CHECK(diags[0].expected().begin()->text == "digit");
    CHECK(diags[0].expected().begin()->kind == peg::ExpectedKind::RuleLabel);
}

TEST_CASE("recover-spec-label-wins-over-the-rule-name")
{
    std::string input = "x;y;";
    peg::Context ctx{input};
    CHECK(Rec::parse(Rec::two, ctx));
    CHECK(ctx.mark() == 4);
    auto diags = ctx.take_diagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].position() == 0);
    CHECK(diags[1].position() == 2);
}

TEST_CASE("recover-marker-node")
{
    // I3: the rule's result type is non-void, so a recovered match produces a
    // node; it is flagged, spans up to the resync point, and has no children.
    std::string input = "x;z";
    peg::Context ctx{input};
    peg::TreeNode* t = Rec::parse_tree(Rec::digit_r, ctx);
    REQUIRE(t != nullptr);
    CHECK(t->recovered());
    CHECK(t->tag == v2test::rule_tag<Rec, Rec::digit_r_tag>());
    CHECK(t->start == 0);
    CHECK(t->end == 2);
    CHECK(t->children.empty());
    CHECK(ctx.mark() == 2);
    CHECK(v2test::tree_to_string(t) ==
          "digit_r[0,2)recovered"); // the node carries the name, not the label
}

// ---------------------------------------------------------------------------
// Cut-committed failures must NOT be recovered. Cut is an explicit commitment
// that the branch must succeed.
// ---------------------------------------------------------------------------
TEST_CASE("recover-cut-committed-failure-not-recovered")
{
    // 'a' commit 'b' / fallback. Once 'a' matches and cut commits, 'b' MUST
    // match - the failure escalates to a hard ParseError. Recovery must not
    // override that commitment.
    std::string input = "ax;"; // 'a' matches, cut commits, 'b' fails on 'x'
    peg::Context ctx{input};
    CHECK_FALSE(Rec::parse(Rec::ab, ctx));
    CHECK(ctx.diagnostics().empty());
}

// ---------------------------------------------------------------------------
// Sync at EOF: recover_eof consumes the rest of the input.
// ---------------------------------------------------------------------------
TEST_CASE("recover-eof-consumes-rest-of-input")
{
    std::string input = "abc"; // no sync element anywhere
    peg::Context ctx{input};
    CHECK(Rec::parse(Rec::all, ctx));
    CHECK(ctx.ended());
    auto diags = ctx.take_diagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].position() == 0);
}

// ---------------------------------------------------------------------------
// Predicate-based sync covers custom conditions like "semicolon OR newline".
// ---------------------------------------------------------------------------
TEST_CASE("recover-predicate-custom-condition")
{
    std::string input = "abc\ndef";
    peg::Context ctx{input};
    CHECK(Rec::parse(Rec::pred_r, ctx));
    CHECK(ctx.mark() == 4); // stops at '\n' (3), consumes it
    auto diags = ctx.take_diagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].position() == 0);
}

TEST_CASE("recover-sync-set-with-several-elements")
{
    const std::string in{"ab}cd;"};
    peg::Context ctx{in};
    peg::RecoverSpec spec = peg::sync_set({';', '}'});
    // find the first element of the set, scanning by hand as the engine does
    std::size_t scan = 0;
    while (scan < in.size() && !spec.is_sync(in[scan])) {
        ++scan;
    }
    CHECK(scan == 2);
    CHECK(spec.kind() == peg::RecoverSpec::Kind::set);
}

// ---------------------------------------------------------------------------
// A cut committed earlier in an enclosing branch makes a rule's failure
// final: recovery only picks up failures nobody has committed to.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(OuterCut, void)
{
    RULE(item) { return ch('x'); };
    RULE(outer_cut) { return ('a' >> cut >> item) | 'z'; };
    RULE(outer_nocut) { return ('a' >> item) | 'z'; };
    PEG_RECOVER(item, peg::sync_set({';'}));
    PEG_START(outer_cut);
};

TEST_CASE("recover-a-cut-committed-enclosing-branch-is-final")
{
    {
        const std::string in{"a;"};
        peg::Context ctx{in};
        CHECK_FALSE(OuterCut::parse(OuterCut::outer_cut, ctx));
        CHECK(ctx.diagnostics().empty());
    }
    {
        // Without the cut the same failure is recovered.
        const std::string in{"a;"};
        peg::Context ctx{in};
        CHECK(OuterCut::parse(OuterCut::outer_nocut, ctx));
        CHECK(ctx.mark() == 2);
        REQUIRE(ctx.diagnostics().size() == 1);
    }
}

// ---------------------------------------------------------------------------
// recover_predicate has to take the Context's element type; a grammar does
// not know it. PEG_RECOVER keeps the spec's exact type, so the rule checks
// that the two go together at compile time, and names the element type the
// predicate was written for. (The negative case - a predicate the element
// cannot be passed to - is a must-not-compile test.)
// ---------------------------------------------------------------------------
static_assert(std::is_same_v<decltype(Rec::pred_r_recover)::element_type, char>);

// ---------------------------------------------------------------------------
// A spec converted to plain RecoverSpec keeps the call made for the element
// type the predicate was written for, and a type key: the rule checks the key
// when it is first used for a Context.
// ---------------------------------------------------------------------------
namespace
{
const peg::RecoverSpec erased_predicate = peg::recover_predicate([](char c) { return c == ';'; });

struct PEG_GRAMMAR(Erased, void)
{
    RULE(item) { return rng('0', '9'); };
    PEG_RECOVER(item, erased_predicate);
    PEG_START(item);
};

} // namespace

TEST_CASE("recover-predicate-erased-spec-is-checked-when-the-rule-is-first-used")
{
    {
        // The element type matches: ordinary recovery.
        const std::string chars{"x;"};
        peg::Context ctx{chars};
        CHECK(Erased::parse(Erased::item, ctx));
        CHECK(ctx.mark() == 2);
        REQUIRE(ctx.diagnostics().size() == 1);
    }
    {
        // It does not: the rule cannot be built for this Context.
        const std::wstring wide{L"x;"};
        peg::Context ctx{wide};
        CHECK_THROWS_AS(Erased::parse(Erased::item, ctx), std::logic_error);
    }
}

// The call of a generic lambda's, or of a function pointer's, cannot be made
// without the Context's element type (or the pointer itself): a spec of
// either converted to plain RecoverSpec has lost it, and the rule cannot be
// built.
namespace
{
bool char_is_semi(char c)
{
    return c == ';';
}

const peg::RecoverSpec erased_generic =
    peg::recover_predicate([](const auto& e) { return e == ';'; });
const peg::RecoverSpec erased_function = peg::recover_predicate(&char_is_semi);

struct PEG_GRAMMAR(ErasedGeneric, void)
{
    RULE(item) { return rng('0', '9'); };
    PEG_RECOVER(item, erased_generic);
    PEG_START(item);
};

struct PEG_GRAMMAR(ErasedFunction, void)
{
    RULE(item) { return rng('0', '9'); };
    PEG_RECOVER(item, erased_function);
    PEG_START(item);
};
} // namespace

TEST_CASE("recover-a-generic-or-function-predicate-erased-to-RecoverSpec-is-rejected")
{
    const std::string chars{"x;"};
    {
        peg::Context ctx{chars};
        CHECK_THROWS_AS(ErasedGeneric::parse(ErasedGeneric::item, ctx), std::logic_error);
    }
    {
        peg::Context ctx{chars};
        CHECK_THROWS_AS(ErasedFunction::parse(ErasedFunction::item, ctx), std::logic_error);
    }
}

// A recovered match is a success in the memo, and its diagnostic came of
// running the rule. The memo goes with the diagnostics that are taken, so a
// later parse on the same Context recovers, and reports, again.
struct PEG_GRAMMAR(RecAgain, void)
{
    RULE(num) { return rng('0', '9'); };
    RULE(list) { return *num; };
    PEG_RECOVER(num, peg::sync_set({';'}));
    PEG_LABEL(num, "digit");
    PEG_START(list);
};

TEST_CASE("recover-a-later-parse-reports-a-memoized-recovery-again")
{
    std::string input = "x;y;z";
    peg::Context ctx{input};
    REQUIRE(RecAgain::parse(ctx));
    REQUIRE(ctx.take_diagnostics().size() == 3);

    ctx.reset(0);
    REQUIRE(RecAgain::parse(ctx));
    CHECK(ctx.take_diagnostics().size() == 3);
}

// What is undone is not reported. Actions run for the matches of the final
// tree only; the diagnostics follow the same matches. A recovery leaves its
// diagnostic in the list only if nothing undoes the match: a branch that is
// given up, an iteration that fails, the operand of a predicate, a rule that
// fails after it, the run of the skipper.
struct PEG_GRAMMAR(RecUndone, void)
{
    RULE(digit_u) { return rng('0', '9'); };
    RULE(stmt) { return digit_u >> ';'; };
    RULE(top) { return (stmt >> '!') | +alpha; };
    RULE(whole) { return (stmt >> '!') | ('?' >> eof); };
    RULE(list) { return +(stmt >> ';') | +alpha; };
    RULE(block) { return stmt >> '#'; };
    RULE(after_lookahead) { return &(stmt >> '!') >> stmt >> '!' >> eof; };
    PEG_RECOVER(stmt, peg::sync_set({';'}, "a statement"));
    PEG_START(top);
};

TEST_CASE("recover-what-a-backtracked-branch-recovered-is-not-reported")
{
    {
        // stmt recovers, '!' fails, and the other branch matches: nothing of
        // the first branch is in the parse.
        std::string input = "ok;";
        peg::Context ctx{input};
        REQUIRE(RecUndone::parse(ctx));
        CHECK(ctx.diagnostics().empty());
    }
    {
        // The branch that recovers is the one that matches: one diagnostic.
        std::string input = "x;!";
        peg::Context ctx{input};
        REQUIRE(RecUndone::parse(ctx));
        REQUIRE(ctx.diagnostics().size() == 1);
        CHECK(ctx.diagnostics()[0].position() == 0);
        CHECK(ctx.diagnostics()[0].expected().begin()->text == "a statement");
    }
}

TEST_CASE("recover-a-failed-parse-reports-no-recovery")
{
    std::string input = "x;";
    peg::Context ctx{input};
    CHECK_FALSE(RecUndone::parse(RecUndone::whole, ctx));
    CHECK(ctx.diagnostics().empty());
}

TEST_CASE("recover-a-failing-iteration-is-not-reported")
{
    // stmt recovers up past the ';', so ';' finds nothing: the iteration
    // fails, and the other branch matches.
    std::string input = "ok;";
    peg::Context ctx{input};
    REQUIRE(RecUndone::parse(RecUndone::list, ctx));
    CHECK(ctx.diagnostics().empty());
}

TEST_CASE("recover-a-rule-that-fails-after-a-recovery-is-not-reported")
{
    {
        std::string input = "x;#";
        peg::Context ctx{input};
        REQUIRE(RecUndone::parse(RecUndone::block, ctx));
        CHECK(ctx.diagnostics().size() == 1);
    }
    {
        // '#' is not there after the recovered statement.
        std::string input = "x;%";
        peg::Context ctx{input};
        CHECK_FALSE(RecUndone::parse(RecUndone::block, ctx));
        CHECK(ctx.diagnostics().empty());
    }
}

TEST_CASE("recover-a-predicates-operand-is-not-reported-and-its-memo-hit-is")
{
    // stmt recovers inside the lookahead, which is undone; the stmt after it
    // is that match, found in the memo.
    std::string input = "x;!";
    peg::Context ctx{input};
    REQUIRE(RecUndone::parse(RecUndone::after_lookahead, ctx));
    REQUIRE(ctx.diagnostics().size() == 1);
    CHECK(ctx.diagnostics()[0].position() == 0);
}

// A left-recursive head runs its body again for a longer match. A run that
// fails or does not grow the match is undone with its recoveries; a longer
// match holds the one before, and its recoveries with it.
struct PEG_GRAMMAR(RecLr, void)
{
    RULE(item) { return rng('0', '9'); };
    RULE(expr) { return (expr >> '+' >> item) | item; };
    PEG_RECOVER(item, peg::sync_set({';'}, "an item"));
    PEG_START(expr);
};

TEST_CASE("recover-left-recursion-reports-each-recovery-once")
{
    for (const std::string input : {"1+?;+2", "1+2+?;"}) {
        peg::Context ctx{input};
        REQUIRE(RecLr::parse(ctx));
        REQUIRE(ctx.diagnostics().size() == 1);
        CHECK(ctx.diagnostics()[0].position() == input.find('?'));
        CHECK(ctx.diagnostics()[0].expected().begin()->text == "an item");
    }
}

// The skipper's match is over when it returns: nothing it recovered is a
// recovery of the parse. At the joint the note does not match, and recovers
// up to the blank; the lookahead keeps it from being tried elsewhere.
struct PEG_GRAMMAR(RecSkip, void)
{
    RULE(note) { return lit("#!"); };
    RULE(ws) { return -(&ch('#') >> note) >> *blank; };
    RULE(word) { return lexeme(+alpha); };
    RULE(pair) { return word >> word; };
    PEG_RECOVER(note, peg::sync_set({' '}, "a note"));
    PEG_SKIPPER(ws);
    PEG_START(pair);
};

TEST_CASE("recover-what-the-skipper-recovered-is-not-reported")
{
    std::string input = "ab#  cd";
    peg::Context ctx{input};
    REQUIRE(RecSkip::parse(ctx));
    CHECK(ctx.diagnostics().empty());
}

// ---------------------------------------------------------------------------
// Token streams. The end of a recovery's input is the end of the Context's
// input: a token stream used with a recovery has no EOF token in it, eof is
// the end, and a statement list ends there without a diagnostic.
// sync_set compares a token with the set by its .id, as tok_is matches a
// token by it. recover_predicate takes what pred does: the predicate may
// take the element by value or by const reference, be generic, a functor or
// a function pointer. (A token with no .id under sync_set, recover_eol over
// a token stream and a predicate the element cannot be passed to are
// must-not-compile tests.)
// ---------------------------------------------------------------------------
namespace
{
struct RecToken
{
    int id;
};
inline constexpr int RT_NUM = 1;
inline constexpr int RT_PLUS = 2;
inline constexpr int RT_SEMI = 3;
inline constexpr int RT_NAME = 4;

constexpr auto rt(int id)
{
    return peg::tok_is<RecToken, int>{id};
}

constexpr bool rt_is_semi(const RecToken& t)
{
    return t.id == RT_SEMI;
}

struct RtIsSemi
{
    constexpr bool operator()(const RecToken& t) const { return t.id == RT_SEMI; }
};

// sum = number ('+' number)*, where a number is 1. stat = sum ';': 1 when it
// was parsed, 0 when it was recovered, so the file shows what a recovery
// took with it. One stat rule per form of the spec.
struct PEG_GRAMMAR(RecTokens, std::vector<int>)
{
    RULE(number, long long) { return rt(RT_NUM); };
    ACT(number) = [](auto&, peg::Span) -> long long {
        return 1;
    };
    RULE(sum, long long) { return number >> *(rt(RT_PLUS) >> number); };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest) {
            first += v;
        }
        return first;
    };
    RULE(stat_set, int) { return sum >> rt(RT_SEMI); };
    RULE(stat_by_ref, int) { return sum >> rt(RT_SEMI); };
    RULE(stat_generic, int) { return sum >> rt(RT_SEMI); };
    RULE(stat_auto, int) { return sum >> rt(RT_SEMI); };
    RULE(stat_functor, int) { return sum >> rt(RT_SEMI); };
    RULE(stat_function, int) { return sum >> rt(RT_SEMI); };
    ACT(stat_set) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    ACT(stat_by_ref) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    ACT(stat_generic) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    ACT(stat_auto) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    ACT(stat_functor) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    ACT(stat_function) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    RULE(file_set) { return *stat_set >> eof; };
    RULE(file_by_ref) { return *stat_by_ref >> eof; };
    RULE(file_generic) { return *stat_generic >> eof; };
    RULE(file_auto) { return *stat_auto >> eof; };
    RULE(file_functor) { return *stat_functor >> eof; };
    RULE(file_function) { return *stat_function >> eof; };
    PEG_RECOVER(stat_set, peg::sync_set({RT_SEMI}, "a statement"));
    PEG_RECOVER(stat_by_ref,
                peg::recover_predicate([](const RecToken& t) { return t.id == RT_SEMI; },
                                       "a statement"));
    PEG_RECOVER(stat_generic,
                peg::recover_predicate([](const auto& t) { return t.id == RT_SEMI; },
                                       "a statement"));
    PEG_RECOVER(stat_auto,
                peg::recover_predicate([](auto t) { return t.id == RT_SEMI; }, "a statement"));
    PEG_RECOVER(stat_functor, peg::recover_predicate(RtIsSemi{}, "a statement"));
    PEG_RECOVER(stat_function, peg::recover_predicate(&rt_is_semi, "a statement"));
    PEG_START(file_set);
};

// What a file rule makes of tokens: its statements, and its recoveries.
struct TokenFile
{
    std::optional<std::vector<int>> statements;
    std::vector<peg::Diagnostic> diagnostics;
};

template<class Tag>
TokenFile token_file(peg::rule_ref<Tag> rule, const std::vector<RecToken>& tokens)
{
    peg::Context ctx{tokens};
    TokenFile out;
    out.statements = RecTokens::parse_ast(rule, ctx);
    out.diagnostics = ctx.diagnostics();
    return out;
}

std::vector<std::size_t> positions(const std::vector<peg::Diagnostic>& diagnostics)
{
    std::vector<std::size_t> at;
    for (const peg::Diagnostic& d : diagnostics) {
        at.push_back(d.position());
    }
    return at;
}

// The three inputs every form of the spec is held to.
const std::vector<RecToken> rt_bad_then_good{RecToken{RT_NAME},
                                             RecToken{RT_SEMI},
                                             RecToken{RT_NUM},
                                             RecToken{RT_PLUS},
                                             RecToken{RT_NUM},
                                             RecToken{RT_SEMI}};
const std::vector<RecToken> rt_all_good{RecToken{RT_NUM},
                                        RecToken{RT_PLUS},
                                        RecToken{RT_NUM},
                                        RecToken{RT_SEMI},
                                        RecToken{RT_NUM},
                                        RecToken{RT_SEMI}};
const std::vector<RecToken> rt_truncated{
    RecToken{RT_NUM}, RecToken{RT_SEMI}, RecToken{RT_NUM}, RecToken{RT_PLUS}};

template<class Tag>
void check_token_recovery(peg::rule_ref<Tag> rule)
{
    {
        // A bad statement is recovered up to its ';': the one after it
        // stands, and the recovery is reported where the bad one starts.
        const TokenFile file = token_file(rule, rt_bad_then_good);
        REQUIRE(file.statements.has_value());
        const std::vector<int> recovered_then_parsed{0, 1};
        CHECK(*file.statements == recovered_then_parsed);
        REQUIRE(file.diagnostics.size() == 1);
        CHECK(file.diagnostics[0].position() == 0);
        CHECK(file.diagnostics[0].expected().begin()->text == "a statement");
    }
    {
        // The list ends at the end of the input. The stat that fails there is
        // not recovered - there is nothing left to resync to - and so there
        // is nothing to report.
        const TokenFile file = token_file(rule, rt_all_good);
        REQUIRE(file.statements.has_value());
        const std::vector<int> parsed{1, 1};
        CHECK(*file.statements == parsed);
        CHECK(file.diagnostics.empty());
    }
    {
        // A last statement that never ends: recovered up to the end of the
        // input, and reported where it starts.
        const TokenFile file = token_file(rule, rt_truncated);
        REQUIRE(file.statements.has_value());
        const std::vector<int> parsed_then_recovered{1, 0};
        CHECK(*file.statements == parsed_then_recovered);
        const std::vector<std::size_t> at_2{2};
        CHECK(positions(file.diagnostics) == at_2);
    }
}
} // namespace

TEST_CASE("recover-sync-set-matches-a-token-by-its-id")
{
    check_token_recovery(RecTokens::file_set);
}

TEST_CASE("recover-predicate-takes-what-pred-takes")
{
    check_token_recovery(RecTokens::file_by_ref);   // [](const RecToken&)
    check_token_recovery(RecTokens::file_generic);  // [](const auto&)
    check_token_recovery(RecTokens::file_auto);     // [](auto)
    check_token_recovery(RecTokens::file_functor);  // a functor object
    check_token_recovery(RecTokens::file_function); // a function pointer
}

// An enum element sync_set compares with the set as an integer.
enum class RecEnumTok : int
{
    num,
    plus,
    semi,
    name
};

struct PEG_GRAMMAR(RecEnum, std::vector<int>)
{
    RULE(number, long long) { return ch(RecEnumTok::num); };
    ACT(number) = [](auto&, peg::Span) -> long long {
        return 1;
    };
    RULE(sum, long long) { return number >> *(ch(RecEnumTok::plus) >> number); };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest) {
            first += v;
        }
        return first;
    };
    RULE(stat, int) { return sum >> ch(RecEnumTok::semi); };
    ACT(stat) = [](auto&, peg::Span, long long) -> int {
        return 1;
    };
    RULE(file) { return *stat >> eof; };
    PEG_RECOVER(stat, peg::sync_set({RecEnumTok::semi}, "a statement"));
    PEG_START(file);
};

TEST_CASE("recover-sync-set-matches-an-enum-element")
{
    const std::vector<RecEnumTok> tokens{RecEnumTok::name,
                                         RecEnumTok::semi,
                                         RecEnumTok::num,
                                         RecEnumTok::plus,
                                         RecEnumTok::num,
                                         RecEnumTok::semi};
    peg::Context ctx{tokens};
    const auto file = RecEnum::parse_ast(ctx);
    REQUIRE(file.has_value());
    const std::vector<int> recovered_then_parsed{0, 1};
    CHECK(*file == recovered_then_parsed);
    REQUIRE(ctx.diagnostics().size() == 1);
    CHECK(ctx.diagnostics()[0].position() == 0);
}
