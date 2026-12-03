// Expression-level behavior and cut semantics on the v2 engine (parse side).
// Ported from the v1 parser_test.cpp; expression types without rules are
// parsed directly, the rest through small grammars.
#include "doctest.h"

#include <string>

#include "support.hpp"

// ---------------------------------------------------------------------------
// Grammars shared by the cases below. Rules are listed in no particular
// order on purpose: any order is part of the contract.
// ---------------------------------------------------------------------------
PEG_GRAMMAR(CutG, void)
{
    RULE(g1)
    {
        return ('a' >> cut) | 'b';
    };
    RULE(g2)
    {
        return ('a' >> cut >> 'x') | 'a';
    };
    RULE(g3)
    {
        return *(&rng('a', 'a') >> cut);
    };
    RULE(g4)
    {
        return 2 * ('a' >> cut >> 'b');
    };
    RULE(evict)
    {
        return ('a' >> cut >> -lit("b")) | 'a';
    };
    PEG_START(g1);
};

PEG_GRAMMAR(SkipG, void)
{
    RULE(ws)
    {
        return *blank;
    };
    RULE(pair)
    {
        return alpha >> alpha;
    };
    RULE(ident)
    {
        return lexeme(alpha >> +alnum) >> lit("!");
    };
    RULE(list)
    {
        return digit >> *(',' >> digit) >> eof;
    };
    PEG_SKIPPER(ws);
    PEG_START(pair);
};

TEST_CASE("empty-expression-always-succeeds")
{
    std::string input = "abc";
    peg::Context ctx{input};
    CHECK(peg::eps.parse(ctx).success);
    CHECK(ctx.current() == 'a'); // empty does not consume
}

TEST_CASE("literal-rollback-on-partial-match")
{
    {
        std::string input = "intxyz";
        peg::Context ctx{input};
        CHECK(peg::lit("int").parse(ctx).success);
        CHECK(ctx.current() == 'x');
    }
    {
        // A non-matching literal must restore position.
        std::string input = "inx";
        peg::Context ctx{input};
        CHECK_FALSE(peg::lit("int").parse(ctx).success);
        CHECK(ctx.mark() == 0);
    }
    {
        // ... also when the input ends mid-literal
        std::string input = "in";
        peg::Context ctx{input};
        CHECK_FALSE(peg::lit("int").parse(ctx).success);
        CHECK(ctx.mark() == 0);
    }
}

TEST_CASE("cut-committed-failure-surfaces-via-take-error")
{
    // `('a' >> cut) | 'b'` on input "b": the first alternative fails to match
    // 'a', so cut is never set; the second alternative matches.
    {
        std::string input = "b";
        peg::Context ctx{input};
        CHECK(CutG::parse(CutG::g1, ctx));
    }

    // `('a' >> cut >> 'x') | 'a'` on input "ab": the first alternative
    // matches 'a', sets cut, then fails on 'x'. The ParseError thrown inside
    // is caught at the entry and reported as a plain failure; the diagnostic
    // is queryable via take_error().
    {
        std::string input = "ab";
        peg::Context ctx{input};
        CHECK_FALSE(CutG::parse(CutG::g2, ctx));
        auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 1); // where 'x' was expected, after 'a'
        CHECK_FALSE(err->expected().empty());
        CHECK(err->expected().begin()->text == "'x'");
    }
}

TEST_CASE("repetition-stops-on-no-progress")
{
    // `*(empty)` would loop forever without no-progress detection.
    std::string input = "abc";
    peg::Context ctx{input};
    CHECK((*peg::eps).parse(ctx).success);
    CHECK(ctx.current() == 'a');
}

TEST_CASE("repetition-cut-on-no-progress-does-not-throw")
{
    // A successful no-progress iteration that sets cut (e.g. via a lookahead)
    // must NOT throw when the loop exits via the no-progress branch. Only
    // cut-committed child failures escalate.
    //
    // *((&'a') >> cut) on "abc": iteration 1 succeeds without consuming and
    // sets cut; the loop breaks on no progress. Must succeed, not throw.
    std::string input = "abc";
    peg::Context ctx{input};
    CHECK(CutG::parse(CutG::g3, ctx));
    CHECK(ctx.current() == 'a');
}

TEST_CASE("literal-records-expected-on-failure")
{
    std::string input = "xyz";
    peg::Context ctx{input};
    CHECK_FALSE(peg::lit("foo").parse(ctx).success);
    CHECK(ctx.has_error());
    CHECK(ctx.expected().size() == 1);
    CHECK(ctx.expected().begin()->kind == peg::ExpectedKind::Literal);
    CHECK(ctx.expected().begin()->text == "\"foo\"");
}

TEST_CASE("range-records-range-expected")
{
    std::string input = "0";
    peg::Context ctx{input};
    CHECK_FALSE(peg::rng('a', 'z').parse(ctx).success);
    CHECK(ctx.has_error());
    CHECK(ctx.expected().size() == 1);
    CHECK(ctx.expected().begin()->kind == peg::ExpectedKind::Range);
    CHECK(ctx.expected().begin()->text == "'a'..'z'");
}

TEST_CASE("set-and-named-leaves-record-a-readable-expectation")
{
    {
        std::string input = "0";
        peg::Context ctx{input};
        CHECK_FALSE(peg::set("abc").parse(ctx).success);
        REQUIRE(ctx.expected().size() == 1);
        CHECK(ctx.expected().begin()->text == "'a', 'b', 'c'");
    }
    {
        std::string input = "x";
        peg::Context ctx{input};
        CHECK_FALSE(peg::digit.parse(ctx).success);
        REQUIRE(ctx.expected().size() == 1);
        CHECK(ctx.expected().begin()->text == "<digit>");
    }
    {
        // Only the furthest position's expectations are kept: the leaf that
        // fails last wins, and an earlier failure is dropped.
        std::string input = "a7";
        peg::Context ctx{input};
        CHECK_FALSE((peg::alpha >> peg::digit >> peg::alpha).parse(ctx).success);
        REQUIRE(ctx.expected().size() == 1);
        CHECK(ctx.furthest_failure_pos() == 2);
        CHECK(ctx.expected().begin()->text == "<letter>");
    }
}

TEST_CASE("bounded-repetition-cut-failure-does-not-throw")
{
    // A cut inside a BOUNDED repetition commits only to that repetition's
    // scope. On child failure the loop stops and returns the iterations
    // matched so far - it does not escalate to peg::ParseError.
    //
    // 2 * ('a' >> cut >> 'b') on "ax": the whole rule fails normally (it
    // wanted two a..b pairs), but no cut-committed ParseError is involved.
    std::string input = "ax";
    peg::Context ctx{input};
    CHECK_FALSE(CutG::parse(CutG::g4, ctx));
    CHECK(ctx.cut_depth() == 0);
    // The failure is a regular one: 'b' was expected at 1.
    REQUIRE(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 1);
    CHECK(ctx.expected().begin()->text == "'b'");
}

TEST_CASE("eof-and-eol")
{
    {
        std::string input = "ab";
        peg::Context ctx{input};
        CHECK_FALSE(peg::eof.parse(ctx).success);
        ctx.reset(2);
        CHECK(peg::eof.parse(ctx).success);
    }
    {
        for (const char* s : {"\n", "\r\n", "\r"}) {
            std::string input = s;
            peg::Context ctx{input};
            CHECK_MESSAGE(peg::eol.parse(ctx).success, s);
            CHECK(ctx.ended());
        }
    }
    {
        std::string input = "x";
        peg::Context ctx{input};
        CHECK_FALSE(peg::eol.parse(ctx).success);
        CHECK(ctx.mark() == 0);
    }
}

TEST_CASE("counted-repetition-runs-exactly-n-times")
{
    std::string input = "aaaa";
    peg::Context ctx{input};
    CHECK((2 * peg::alpha).parse(ctx).success);
    CHECK(ctx.mark() == 2);
}

TEST_CASE("skipper-runs-between-children-and-not-inside-lexeme")
{
    {
        // Leading whitespace at the grammar boundary, and between children.
        std::string input = "  a  b ";
        peg::Context ctx{input};
        CHECK(SkipG::parse(SkipG::pair, ctx));
        CHECK(ctx.mark() == 6); // trailing whitespace is not consumed
    }
    {
        // Between the lexeme and what follows it.
        std::string input = "ab !";
        peg::Context ctx{input};
        CHECK(SkipG::parse(SkipG::ident, ctx));
        CHECK(ctx.mark() == 4);
    }
    {
        // But not inside the lexeme: its children are adjacent, so "a b" is
        // not an identifier.
        std::string input = "a b!";
        peg::Context ctx{input};
        CHECK_FALSE(SkipG::parse(SkipG::ident, ctx));
        CHECK(ctx.mark() == 0);
    }
    {
        std::string input = "1, 2,3";
        peg::Context ctx{input};
        CHECK(SkipG::parse(SkipG::list, ctx));
        CHECK(ctx.ended());
    }
    {
        // From the start rule.
        std::string input = "z z";
        peg::Context ctx{input};
        CHECK(SkipG::parse(ctx));
    }
    {
        std::string input = "1,2";
        CHECK(SkipG::parse_string(SkipG::list, input));
        CHECK(SkipG::parse_string(SkipG::list, "1, 2"));
    }
}

TEST_CASE("parse-is-a-partial-match")
{
    // A rule matches at ctx.mark() even if input remains; the position tells
    // how much was consumed.
    std::string input = "abzzz";
    peg::Context ctx{input};
    CHECK(SkipG::parse(SkipG::pair, ctx));
    CHECK(ctx.mark() == 2);
    CHECK_FALSE(ctx.ended());
}

TEST_CASE("cut-evicts-memo-during-real-parse")
{
    // ('a' >> cut >> -'b') | 'a' on "a": the first alternative matches and
    // commits via cut. The eviction itself is internal, but a regression that
    // breaks memo pruning would surface as a stale-hit misparse.
    std::string input = "a";
    peg::Context ctx{input};
    CHECK(CutG::parse(CutG::evict, ctx));
    CHECK(ctx.ended());
}
