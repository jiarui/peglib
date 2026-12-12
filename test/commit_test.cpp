#include "doctest.h"

#include <ranges>
#include <string>

#include "support.hpp"

namespace
{
struct PEG_GRAMMAR(CommitCore, void)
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

struct PEG_GRAMMAR(CommitRecovery, void)
{
    RULE(strict) { return commit(ch('x') >> cut >> ch('y')); };
    PEG_RECOVER(strict, peg::sync_set({'!'}));
    RULE(recovered) { return attempt(strict); };
    PEG_RECOVER(recovered, peg::sync_set({'!'}));
    RULE(item) { return ch('q'); };
    PEG_RECOVER(item, peg::sync_set({'!'}));
    RULE(outer) { return commit(cut >> item); };
    PEG_START(outer);
};

struct PEG_GRAMMAR(CommitLeftRecursion, void)
{
    RULE(n) { return +digit; };
    RULE(e) { return (e >> '+' >> commit(cut >> n)) | n; };
    PEG_START(e);
};

struct PEG_GRAMMAR(CommitFinalRecovery, void)
{
    RULE(b) { return h; };
    RULE(h) { return (b >> ch('x')) | ch('q'); };
    PEG_RECOVER(h, peg::sync_set({'!'}));
    RULE(s) { return &h >> b >> eof; };
    PEG_START(s);
};

struct PEG_GRAMMAR(CommitDiagnosticPackrat, void)
{
    RULE(r) { return ch('a') >> -r >> -r; };
    RULE(s) { return r >> eof; };
    PEG_START(s);
};

struct PEG_GRAMMAR(CommitSkipper, void)
{
    RULE(ws) { return commit(ch(' ') >> cut >> ch(' ')) | *blank; };
    RULE(s) { return ch(' ') >> ch('!'); };
    PEG_SKIPPER(ws);
    PEG_START(s);
};
} // namespace

TEST_CASE("commit: Abort cannot backtrack, with or without the memo")
{
    constexpr std::size_t limits[]{peg::Context<char>::no_memo_limit, 0, 1, 8};
    for (const std::size_t limit : limits) {
        const std::string in{"x!"};
        peg::Context ctx{in};
        ctx.memo_limit(limit);
        CHECK_FALSE(CommitCore::parse(CommitCore::speculative, ctx));
        CHECK(ctx.take_error().has_value());
    }
}

TEST_CASE("commit: success leaves no commitment for the caller")
{
    CHECK(CommitCore::parse_string(CommitCore::success, "xy"));
    CHECK_FALSE(CommitCore::parse_string(CommitCore::success, "xy?"));
}

TEST_CASE("commit: each repetition iteration owns its region")
{
    CHECK(CommitCore::parse_string(CommitCore::per_iteration, "xyxy"));
    CHECK_FALSE(CommitCore::parse_string(CommitCore::per_iteration, "xyxx"));
}

TEST_CASE("commit: attempt downgrades Abort and rewinds")
{
    const std::string in{"x!"};
    peg::Context ctx{in};
    CHECK(CommitCore::parse(CommitCore::attempted, ctx));
    CHECK(ctx.ended());
}

TEST_CASE("recovery: local Abort bypasses recovery, attempt enables it")
{
    const std::string in{"x!"};
    peg::Context strict{in};
    CHECK_FALSE(CommitRecovery::parse(CommitRecovery::strict, strict));
    CHECK(strict.diagnostics().empty());

    peg::Context recovered{in};
    CHECK(CommitRecovery::parse(CommitRecovery::recovered, recovered));
    CHECK(recovered.mark() == 2);
    CHECK(recovered.diagnostics().size() == 1);
}

TEST_CASE("recovery: an outer commit does not disable a rule's own recovery")
{
    const std::string in{"!"};
    peg::Context ctx{in};
    CHECK(CommitRecovery::parse(ctx));
    CHECK(ctx.mark() == 1);
    CHECK(ctx.diagnostics().size() == 1);
}

TEST_CASE("left recursion: Abort supersedes a longer provisional seed")
{
    CHECK(CommitLeftRecursion::parse_string("1+2"));
    for (const std::size_t limit : {std::size_t{0}, std::size_t{1}, std::size_t{8}}) {
        const std::string in{"1+2+"};
        peg::Context ctx{in};
        ctx.memo_limit(limit);
        CHECK_FALSE(CommitLeftRecursion::parse(ctx));
    }
}

TEST_CASE("skipper: leading Abort stays inside the implicit attempt")
{
    const std::string in{" !"};
    peg::Context ctx{in};
    CHECK_NOTHROW(CommitSkipper::parse(ctx));
    CHECK(ctx.ended());
}

TEST_CASE("left recursion: final recovery invalidates answers built from the failure seed")
{
    constexpr std::size_t limits[]{peg::Context<char>::no_memo_limit, 0, 1, 2, 8};
    for (const std::size_t limit : limits) {
        const std::string in{"!"};
        peg::Context ctx{in};
        ctx.memo_limit(limit);
        REQUIRE_MESSAGE(CommitFinalRecovery::parse(ctx), "limit ", limit);
        CHECK(ctx.mark() == 1);
        REQUIRE(ctx.diagnostics().size() == 1);
    }
}

TEST_CASE("diagnostics: one-pass summaries keep packrat and replay on memo hits")
{
    std::string in(24, 'a');
    in += '!';
    peg::Context ctx{in};
    CHECK_FALSE(CommitDiagnosticPackrat::parse(ctx));
    const auto error = ctx.take_error();
    REQUIRE(error.has_value());
    CHECK(error->position() == in.size() - 1);

    std::string short_in(8, 'a');
    short_in += '!';
    for (const std::size_t limit : {std::size_t{1}, std::size_t{8}}) {
        peg::Context capped{short_in};
        capped.memo_limit(limit);
        CHECK_FALSE(CommitDiagnosticPackrat::parse(capped));
        const auto other = capped.take_error();
        REQUIRE(other.has_value());
        CHECK(other->position() == short_in.size() - 1);
        CHECK(std::ranges::equal(other->expected(), error->expected()));
    }
}

TEST_CASE("commit: a nested choice backtracks only before its own cut")
{
    CHECK(CommitCore::parse_string(CommitCore::nested, "xzy"));
    CHECK_FALSE(CommitCore::parse_string(CommitCore::nested, "xq"));
    CHECK_FALSE(CommitCore::parse_string(CommitCore::branch, "xq"));
}

TEST_CASE("commit: an outer cut does not abort a bounded repetition opened later")
{
    CHECK(CommitCore::parse_string(CommitCore::short_choice, "ab"));
    CHECK(CommitCore::parse_string(CommitCore::short_optional, "ab"));
    CHECK(CommitCore::parse_string(CommitCore::short_star, "ab"));
    CHECK(CommitCore::parse_string(CommitCore::exact_choice, "ab"));
}
