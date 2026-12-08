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

#include <stdexcept>
#include <string>
#include <type_traits>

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
// recover_predicate is written for one element type; a grammar does not know
// the Context's. PEG_RECOVER keeps the spec's exact type, so the rule checks
// the two at compile time. (The negative case - a predicate written for
// another element type - is a must-not-compile test.)
// ---------------------------------------------------------------------------
static_assert(std::is_same_v<decltype(Rec::pred_r_recover)::element_type, char>);

// ---------------------------------------------------------------------------
// A spec converted to plain RecoverSpec has lost its element type. The rule
// then checks a type key when it is first used for a Context.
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
