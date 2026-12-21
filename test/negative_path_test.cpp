// Edge cases on the v2 engine that the per-area tests do not reach.
// Ported from the v1 negative_path_test.cpp; temporary files go through the
// RAII TmpFile (DESIGN.md 4.5: no .tmp files left behind).
#include "doctest.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "support.hpp"
#include "peglib/file.h"

struct PEG_GRAMMAR(Evict, void)
{
    RULE(g) { return commit('a' >> cut >> -lit("b")) | 'a'; };
    PEG_START(g);
};

TEST_CASE("[negative] cut-evicts-memo-during-real-parse")
{
    // 'a' then cut then optional 'b', OR just 'a'. On input "a" the first
    // alternative matches 'a', commits via cut, then succeeds overall. After
    // the cut, memo entries for positions before the cut are gone (except
    // those of rules still being evaluated); re-parsing there must not find
    // a stale hit. The eviction itself is internal, but a regression that
    // breaks it surfaces as a stale-hit misparse.
    std::string input = "a";
    peg::Context ctx{input};
    CHECK(Evict::parse(ctx));
    CHECK(ctx.ended());
    ctx.reset(0);
    CHECK(Evict::parse(ctx));
    CHECK(ctx.ended());
}

TEST_CASE("[negative] filesource-non-char-value-type")
{
    // FileSource is general over value_type; only char is exercised by the
    // other tests.
    const v2test::TmpFile tmp{"u16blob.tmp"};
    const std::uint16_t data[] = {1000, 2000, 3000, 4000};
    tmp.write(std::string_view{reinterpret_cast<const char*>(data), sizeof(data)});
    CHECK(std::filesystem::exists(tmp.path));

    auto ctx = peg::from_file<std::uint16_t, 64>(tmp.path);
    CHECK_FALSE(ctx.ended());
    CHECK(ctx.current() == 1000);
    ctx.next();
    CHECK(ctx.current() == 2000);
    ctx.next();
    ctx.next();
    CHECK(ctx.current() == 4000);
    ctx.next();
    CHECK(ctx.ended());
}

TEST_CASE("[negative] tmpfile-removes-its-file")
{
    std::string path;
    {
        const v2test::TmpFile tmp{"lifecycle.tmp", "payload"};
        path = tmp.path;
        CHECK(std::filesystem::exists(path));
    }
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("[negative] sourcemap-locate-past-eof")
{
    // locate does NOT clamp: it positions on the last line and computes a
    // column from the raw offset, so the column may exceed the line's
    // length. Pinned so that real clamping would be a deliberate decision.
    peg::SourceMap map{std::string_view{"ab\ncd"}};
    auto eof = map.locate(4);
    CHECK(eof.line == 2);
    CHECK(eof.column == 2);

    auto past = map.locate(100); // well past EOF
    CHECK(past.line == 2);
    CHECK(past.offset == 100);
}

TEST_CASE("[negative] sourcemap-from-empty-file")
{
    const v2test::TmpFile tmp{"empty.tmp"};
    tmp.write("");
    peg::FileSource<char, 64> fs{tmp.path};
    peg::SourceMap map{fs};
    // A 0-element file still has line 1, column 1 at offset 0.
    auto loc = map.locate(0);
    CHECK(loc.line == 1);
    CHECK(loc.column == 1);
}

TEST_CASE("[negative] parse-over-empty-input")
{
    std::string input;
    peg::Context ctx{input};
    CHECK(ctx.ended());
    CHECK_FALSE(peg::any.parse(ctx).success);
    CHECK(peg::eof.parse(ctx).success);
    CHECK(peg::eps.parse(ctx).success);
    REQUIRE(ctx.has_error());
    CHECK(ctx.expected().begin()->text == "<any element>");
}

TEST_CASE("[negative] take-error-on-unused-context")
{
    // A *successful* parse may still leave has_error() true (intermediate
    // failed attempts are recorded), so "parse returned true" and "no error"
    // are not equivalent. This pins the cleaner guarantee: a Context that
    // has never tried anything reports no error, and take_error() is
    // idempotent.
    std::string input = "12345";
    peg::Context ctx{input};
    CHECK_FALSE(ctx.has_error());
    CHECK_FALSE(ctx.take_error().has_value());
    CHECK_FALSE(ctx.take_error().has_value());
}

TEST_CASE("[negative] a-successful-parse-may-still-record-failures")
{
    // +digit on "7a" succeeds; the probe for a second digit fails at 'a'
    // and that failure is what take_error() reports.
    std::string input = "7a";
    peg::Context ctx{input};
    CHECK((+peg::digit).parse(ctx).success);
    CHECK(ctx.mark() == 1);
    CHECK(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 1);
    CHECK(ctx.expected().begin()->text == "<digit>");
}
