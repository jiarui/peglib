// Expression-level behavior and cut semantics on RecognitionTable: leaf and
// combinator behavior exercised through G::recognize and G::parse.
#include "doctest.h"

#include <string>
#include <string_view>

#include "support.hpp"

struct PEG_GRAMMAR(CutG)
{
    RULE(g1) { return ch('a') | ch('b'); };
    RULE(g2) { return commit(ch('a') >> cut >> ch('x')) | ch('a'); };
    RULE(g3) { return *(commit(cut >> &rng('a', 'a'))); };
    RULE(g4) { return 2 * commit(ch('a') >> cut >> ch('b')); };
    RULE(evict) { return commit(ch('a') >> cut >> -lit("b")) | ch('a'); };
    PEG_START(g1);
};

// Explicit whitespace via ordinary ws rules.
struct PEG_GRAMMAR(ExplicitWsG)
{
    RULE(ws) { return *blank; };
    RULE(pair) { return ws >> alpha >> ws >> alpha; };
    RULE(ident) { return alpha >> *alnum >> ws >> lit("!"); };
    RULE(list) { return digit >> *(ws >> ch(',') >> ws >> digit) >> ws >> eof; };
    PEG_START(pair);
};

struct PEG_GRAMMAR(DirectLeaf)
{
    RULE(eps_rule) { return peg::eps; };
    RULE(lit_int) { return lit("int"); };
    RULE(lit_foo) { return lit("foo"); };
    RULE(rng_az) { return rng('a', 'z'); };
    RULE(set_abc) { return set("abc"); };
    RULE(digit_r) { return peg::digit; };
    RULE(ada) { return peg::alpha >> peg::digit >> peg::alpha; };
    RULE(star_eps) { return *peg::eps; };
    RULE(eof_rule) { return peg::eof; };
    RULE(eol_rule) { return peg::eol; };
    RULE(two_alpha) { return 2 * peg::alpha; };
    PEG_START(eps_rule);
};

namespace
{
bool has_expected(const peg::Context<char>& ctx, peg::ExpectedKind kind, const std::string& text)
{
    for (const auto& item : ctx.expected()) {
        if (item.kind == kind && item.text == text) {
            return true;
        }
    }
    return false;
}
template<class G, class Tag>
bool rec_str(peg::rule_ref<Tag> rule, std::string_view text)
{
    std::string copy{text};
    peg::Context ctx{copy};
    return G::recognize(rule, ctx);
}

template<class Tag>
bool direct(peg::rule_ref<Tag> rule, std::string_view text, std::size_t* pos = nullptr)
{
    std::string copy{text};
    peg::Context ctx{copy};
    const bool ok = DirectLeaf::recognize(rule, ctx);
    if (pos) {
        *pos = ctx.mark();
    }
    return ok;
}
} // namespace

TEST_CASE("empty-expression-always-succeeds")
{
    std::string input = "abc";
    peg::Context ctx{input};
    CHECK(DirectLeaf::recognize(DirectLeaf::eps_rule, ctx));
    CHECK(ctx.current() == 'a');
}

TEST_CASE("literal-rollback-on-partial-match")
{
    std::size_t pos = 999;
    CHECK(direct(DirectLeaf::lit_int, "intxyz", &pos));
    CHECK(pos == 3);
    CHECK_FALSE(direct(DirectLeaf::lit_int, "inx", &pos));
    CHECK(pos == 0);
    CHECK_FALSE(direct(DirectLeaf::lit_int, "in", &pos));
    CHECK(pos == 0);
}

TEST_CASE("cut-committed-failure-surfaces-via-take-error")
{
    {
        std::string input = "b";
        peg::Context ctx{input};
        CHECK(CutG::recognize(CutG::g1, ctx));
    }
    {
        std::string input = "ab";
        peg::Context ctx{input};
        CHECK_FALSE(CutG::recognize(CutG::g2, ctx));
        auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 1);
        CHECK_FALSE(err->expected().empty());
        CHECK(err->expected().begin()->text == "'x'");
    }
}

TEST_CASE("repetition-stops-on-no-progress")
{
    std::string input = "abc";
    peg::Context ctx{input};
    CHECK(DirectLeaf::recognize(DirectLeaf::star_eps, ctx));
    CHECK(ctx.current() == 'a');
}

TEST_CASE("repetition-cut-on-no-progress-does-not-throw")
{
    std::string input = "abc";
    peg::Context ctx{input};
    CHECK(CutG::recognize(CutG::g3, ctx));
    CHECK(ctx.current() == 'a');
}

TEST_CASE("literal-records-expected-on-failure")
{
    std::string input = "xyz";
    peg::Context ctx{input};
    CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::lit_foo, ctx));
    CHECK(ctx.has_error());
    CHECK(has_expected(ctx, peg::ExpectedKind::Literal, "\"foo\""));
}

TEST_CASE("range-records-range-expected")
{
    std::string input = "0";
    peg::Context ctx{input};
    CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::rng_az, ctx));
    CHECK(ctx.has_error());
    CHECK(has_expected(ctx, peg::ExpectedKind::Range, "'a'..'z'"));
}

TEST_CASE("set-and-named-leaves-record-a-readable-expectation")
{
    {
        std::string input = "0";
        peg::Context ctx{input};
        CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::set_abc, ctx));
        CHECK(has_expected(ctx, peg::ExpectedKind::Range, "'a', 'b', 'c'"));
    }
    {
        std::string input = "x";
        peg::Context ctx{input};
        CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::digit_r, ctx));
        CHECK(has_expected(ctx, peg::ExpectedKind::Literal, "<digit>"));
    }
    {
        std::string input = "a7";
        peg::Context ctx{input};
        CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::ada, ctx));
        CHECK(ctx.furthest_failure_pos() == 2);
        CHECK(has_expected(ctx, peg::ExpectedKind::Literal, "<letter>"));
    }
}

TEST_CASE("bounded-repetition-propagates-abort-without-an-exception")
{
    std::string input = "ax";
    peg::Context ctx{input};
    CHECK_FALSE(CutG::recognize(CutG::g4, ctx));
    CHECK(ctx.mark() == 0u);
    REQUIRE(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 1);
    CHECK(has_expected(ctx, peg::ExpectedKind::Literal, "'b'"));
}

TEST_CASE("eof-and-eol")
{
    std::string input = "ab";
    peg::Context ctx{input};
    CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::eof_rule, ctx));
    ctx.reset(2);
    CHECK(DirectLeaf::recognize(DirectLeaf::eof_rule, ctx));
    for (const char* s : {"\n", "\r\n", "\r"}) {
        std::string eol_in = s;
        peg::Context ectx{eol_in};
        CHECK_MESSAGE(DirectLeaf::recognize(DirectLeaf::eol_rule, ectx), s);
        CHECK(ectx.ended());
    }
    std::string x = "x";
    peg::Context xctx{x};
    CHECK_FALSE(DirectLeaf::recognize(DirectLeaf::eol_rule, xctx));
    CHECK(xctx.mark() == 0);
}

TEST_CASE("counted-repetition-runs-exactly-n-times")
{
    std::string input = "aaaa";
    peg::Context ctx{input};
    CHECK(DirectLeaf::recognize(DirectLeaf::two_alpha, ctx));
    CHECK(ctx.mark() == 2);
}

TEST_CASE("explicit-ws-grammar-consumes-whitespace-where-written")
{
    {
        std::string input = "  a  b ";
        peg::Context ctx{input};
        CHECK(ExplicitWsG::recognize(ExplicitWsG::pair, ctx));
        CHECK(ctx.mark() == 6);
    }
    {
        std::string input = "ab !";
        peg::Context ctx{input};
        CHECK(ExplicitWsG::recognize(ExplicitWsG::ident, ctx));
        CHECK(ctx.mark() == 4);
    }
    {
        std::string input = "a b!";
        peg::Context ctx{input};
        CHECK_FALSE(ExplicitWsG::recognize(ExplicitWsG::ident, ctx));
        CHECK(ctx.mark() == 0);
    }
    {
        std::string input = "1, 2,3";
        peg::Context ctx{input};
        CHECK(ExplicitWsG::recognize(ExplicitWsG::list, ctx));
        CHECK(ctx.ended());
    }
    {
        std::string input = "z z";
        peg::Context ctx{input};
        CHECK(ExplicitWsG::recognize(ExplicitWsG::pair, ctx));
        CHECK(ctx.ended());
    }
    CHECK(rec_str<ExplicitWsG>(ExplicitWsG::list, "1,2"));
    CHECK(rec_str<ExplicitWsG>(ExplicitWsG::list, "1, 2"));
}

TEST_CASE("parse-is-a-partial-match")
{
    std::string input = "abzzz";
    peg::Context ctx{input};
    CHECK(ExplicitWsG::recognize(ExplicitWsG::pair, ctx));
    CHECK(ctx.mark() == 2); // consumes "ab" and stops at the first z
}

TEST_CASE("cut-evicts-memo-during-real-parse")
{
    std::string input = "a";
    peg::Context ctx{input};
    CHECK(CutG::recognize(CutG::evict, ctx));
    CHECK(ctx.ended());
}

// A rule may be named like another rule's label member (`stat_label` next to
// `stat`): has_label distinguishes a rule handle from a label by its type.
struct PEG_GRAMMAR(LookAlike)
{
    RULE(stat) { return digit; };
    RULE(stat_label) { return ch(':') >> stat >> ch(':'); };
    RULE(stat_act) { return ch('a') >> stat; };
    RULE(top) { return (stat_label | stat_act | stat) >> eof; };
    PEG_START(top);
};

TEST_CASE("a rule may be named like another rule's label")
{
    for (const char* in : {":7:", "a7", "7"}) {
        if (!rec_str<LookAlike>(LookAlike::top, in)) {
            FAIL("failed to parse ", in);
        }
    }
    {
        const std::string in{":"};
        peg::Context ctx{in};
        CHECK_FALSE(LookAlike::recognize(ctx));
        auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 1);
        bool named = false;
        for (const auto& item : err->expected()) {
            named = named || item.text == "stat";
        }
        CHECK(named);
    }
}

struct PEG_GRAMMAR(HelperChain)
{
    static constexpr auto line_end = lit("\r\n") | ch('\n') | ch('\r');
    template<char Q>
    struct body_char
    {
        constexpr bool operator()(char c) const { return c != Q && c != '\n' && c != '\r'; }
    };
    template<char Q>
    static constexpr auto line_body()
    {
        return *(ch('\\') >> line_end | pred(body_char<Q>{}));
    }
    template<char Q>
    static constexpr auto quoted()
    {
        return ch(Q) >> line_body<Q>() >> ch(Q);
    }
    RULE(text) { return (quoted<'\''>() | quoted<'"'>()) >> line_end; };
    PEG_START(text);
};

TEST_CASE("helper chains in a grammar compile on every supported compiler")
{
    CHECK(rec_str<HelperChain>(HelperChain::text, "\"a\\\nb\"\n"));
    CHECK(rec_str<HelperChain>(HelperChain::text, "'x'\r\n"));
    CHECK_FALSE(rec_str<HelperChain>(HelperChain::text, "\"x\""));
}
