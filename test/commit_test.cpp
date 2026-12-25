#include "doctest.h"

#include <string>
#include <string_view>

#include "support.hpp"

namespace
{
struct PEG_GRAMMAR(CommitCore)
{
    RULE(a) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(fallback) { return a | (ch('x') >> ch('!')); };
    RULE(speculative) { return (-attempt(a) >> ch('q')) | (a >> ch('z')) | (ch('x') >> ch('!')); };
    RULE(attempted) { return attempt(a) | (ch('x') >> ch('!')); };
    RULE(success)
    {
        return ((commit(ch('x') >> cut >> ch('y')) >> ch('!')) | (ch('x') >> ch('y'))) >> eof;
    };
    RULE(per_iteration) { return *(commit(ch('x') >> cut >> ch('y'))) >> eof; };
    RULE(nested) { return commit(ch('x') >> cut >> *(ch('y') | ch('z'))) >> eof; };
    RULE(branch) { return commit((ch('x') >> cut >> ch('y')) | ch('z')) | ch('q'); };
    RULE(short_choice) { return commit(cut >> (2 * ch('a') | ch('a') >> ch('b'))) >> eof; };
    RULE(short_optional)
    {
        return commit(cut >> ((-(2 * ch('a')) >> ch('b')) | (ch('a') >> ch('b')))) >> eof;
    };
    RULE(short_star)
    {
        return commit(cut >> ((*(2 * ch('a')) >> ch('b')) | (ch('a') >> ch('b')))) >> eof;
    };
    RULE(exact_choice) { return commit(cut >> (ch('a') >> ch('a') | ch('a') >> ch('b'))) >> eof; };
    PEG_START(fallback);
};

struct PEG_GRAMMAR(CommitLeftRecursion)
{
    RULE(n) { return +digit; };
    RULE(e) { return (e >> ch('+') >> commit(cut >> n)) | n; };
    PEG_START(e);
};

struct PEG_GRAMMAR(CommitDiagnosticPackrat)
{
    RULE(r) { return ch('a') >> -r >> -r; };
    RULE(s) { return r >> eof; };
    PEG_START(s);
};

template<class Tag>
bool recognize_text(peg::rule_ref<Tag> rule, std::string_view text)
{
    std::string copy{text};
    peg::Context ctx{copy};
    return CommitCore::recognize(rule, ctx);
}

template<class Tag>
bool recognize_lr_text(peg::rule_ref<Tag> rule, std::string_view text)
{
    std::string copy{text};
    peg::Context ctx{copy};
    return CommitLeftRecursion::recognize(rule, ctx);
}
} // namespace

TEST_CASE("commit: Abort cannot backtrack across diagnostic policies")
{
    const std::string in{"x!"};
    peg::Context<char, void, peg::diag_full> fctx{in};
    peg::Context<char, void, peg::diag_single> sctx{in};
    peg::Context<char, void, peg::diag_none> nctx{in};
    CHECK_FALSE(CommitCore::recognize(CommitCore::speculative, fctx));
    CHECK(fctx.take_error().has_value());
    CHECK_FALSE(CommitCore::recognize(CommitCore::speculative, sctx));
    CHECK(sctx.take_error().has_value());
    CHECK_FALSE(CommitCore::recognize(CommitCore::speculative, nctx));
    CHECK(!nctx.take_error().has_value());
}

TEST_CASE("commit: success leaves no commitment for the caller")
{
    CHECK(recognize_text(CommitCore::success, "xy"));
    CHECK_FALSE(recognize_text(CommitCore::success, "xy?"));
}

TEST_CASE("commit: each repetition iteration owns its region")
{
    CHECK(recognize_text(CommitCore::per_iteration, "xyxy"));
    CHECK_FALSE(recognize_text(CommitCore::per_iteration, "xyxx"));
}

TEST_CASE("commit: attempt downgrades Abort and rewinds")
{
    const std::string in{"x!"};
    peg::Context ctx{in};
    CHECK(CommitCore::recognize(CommitCore::attempted, ctx));
    CHECK(ctx.ended());
}

TEST_CASE("left recursion: Abort supersedes a longer provisional seed")
{
    CHECK(recognize_lr_text(CommitLeftRecursion::e, "1+2"));
    const std::string in{"1+2+"};
    peg::Context ctx{in};
    CHECK_FALSE(CommitLeftRecursion::recognize(ctx));
    CHECK(ctx.mark() == 0u);
    CHECK(ctx.has_error());
}

TEST_CASE("diagnostics: one-pass summaries keep packrat and replay on memo hits")
{
    std::string in(24, 'a');
    in += '!';
    peg::Context ctx{in};
    CHECK_FALSE(CommitDiagnosticPackrat::recognize(ctx));
    const auto error = ctx.take_error();
    REQUIRE(error.has_value());
    CHECK(error->position() == in.size() - 1);

    std::string short_in(8, 'a');
    short_in += '!';
    for (const std::size_t extra : {std::size_t{0}, std::size_t{4}}) {
        std::string text(extra, 'a');
        text += short_in;
        peg::Context capped{text};
        CHECK_FALSE(CommitDiagnosticPackrat::recognize(capped));
        const auto other = capped.take_error();
        REQUIRE(other.has_value());
        CHECK(other->position() == text.size() - 1);
    }
    // diag_full vs diag_single furthest position agrees and memo hits replay summaries.
    std::string rpt(16, 'a');
    rpt += '!';
    peg::Context<char, void, peg::diag_full> fc{rpt};
    peg::Context<char, void, peg::diag_single> sc{rpt};
    CHECK_FALSE(CommitDiagnosticPackrat::recognize(fc));
    CHECK_FALSE(CommitDiagnosticPackrat::recognize(sc));
    CHECK(fc.take_error()->position() == sc.take_error()->position());
}

TEST_CASE("commit: a nested choice backtracks only before its own cut")
{
    CHECK(recognize_text(CommitCore::nested, "xzy"));
    CHECK_FALSE(recognize_text(CommitCore::nested, "xq"));
    CHECK_FALSE(recognize_text(CommitCore::branch, "xq"));
}

TEST_CASE("commit: an outer cut does not abort a bounded repetition opened later")
{
    CHECK(recognize_text(CommitCore::short_choice, "ab"));
    CHECK(recognize_text(CommitCore::short_optional, "ab"));
    CHECK(recognize_text(CommitCore::short_star, "ab"));
    CHECK(recognize_text(CommitCore::exact_choice, "ab"));
}
